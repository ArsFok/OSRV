
#include <errno.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

#include <devctl.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include "include/bbs.h"

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

/* Текущее состояние генератора */
static uint64_t g_modulus = 0;
static uint64_t g_state = 0;
static int g_initialized = 0;


/* НОД двух чисел */
static uint64_t gcd_u64(uint64_t a, uint64_t b)
{
    while (b != 0) {
        uint64_t temp = b;
        b = a % b;
        a = temp;
    }
    return a;
}


/* Проверка простоты числа */
static int is_prime(uint32_t n)
{
    if (n < 2)
        return 0;

    if (n % 2 == 0)
        return n == 2;

    for (uint32_t i = 3; (uint64_t)i * i <= n; i += 2) {
        if (n % i == 0)
            return 0;
    }

    return 1;
}


/* Проверка параметров генератора */
static int validate_params(
    const bbs::BBSParams *params,
    uint64_t *modulus)
{
    if (params == NULL)
        return 0;

    if (!is_prime(params->p) || !is_prime(params->q))
        return 0;

    if (params->p == params->q)
        return 0;

    /* Проверяем, что p и q — числа Блюма */
    if (params->p % 4 != 3 || params->q % 4 != 3)
        return 0;

    uint64_t m = (uint64_t)params->p * params->q;

    if (gcd_u64(params->seed, m) != 1)
        return 0;

    *modulus = m;
    return 1;
}


/* Умножение по модулю без переполнения */
static uint64_t mul_mod(uint64_t a, uint64_t b, uint64_t mod)
{
    uint64_t result = 0;
    a %= mod;

    while (b > 0) {
        if (b & 1) {
            if (result >= mod - a)
                result -= mod - a;
            else
                result += a;
        }

        b >>= 1;

        if (b > 0) {
            if (a >= mod - a)
                a -= mod - a;
            else
                a += a;
        }
    }

    return result;
}


/* Обработчик запросов клиента */
static int io_devctl(
    resmgr_context_t *ctp,
    io_devctl_t *msg,
    RESMGR_OCB_T *ocb)
{
    int status;

    /* Передаём стандартные команды системному обработчику */
    status = iofunc_devctl_default(ctp, msg, ocb);

    if (status != _RESMGR_DEFAULT)
        return status;

    switch (msg->i.dcmd) {

        /* Запрос 1: установка параметров генератора */
        case SET_GEN_PARAMS:
        {
            if (msg->i.nbytes != sizeof(bbs::BBSParams))
                return EINVAL;

            bbs::BBSParams *params =
                reinterpret_cast<bbs::BBSParams *>(
                    _DEVCTL_DATA(msg->i));

            uint64_t modulus;

            if (!validate_params(params, &modulus)) {
                fprintf(stderr, "[SERVER] Invalid BBS parameters\n");
                return EINVAL;
            }

            g_modulus = modulus;
            g_state = params->seed % g_modulus;
            g_initialized = 1;

            printf("[SERVER] BBS parameters initialized\n");
            printf("[SERVER] p = %u, q = %u, seed = %u\n",
                   params->p, params->q, params->seed);

            msg->o.ret_val = EOK;
            msg->o.nbytes = 0;

            return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
        }

        /* Запрос 2: получение очередного элемента ПСП */
        case GET_ELEMENT:
        {
            if (msg->i.nbytes != sizeof(uint32_t))
                return EINVAL;

            if (!g_initialized)
                return EINVAL;

            /* x(n+1) = x(n)^2 mod M */
            g_state = mul_mod(g_state, g_state, g_modulus);

            /* Получаем бит чётности */
            uint32_t result = (uint32_t)(g_state & 1ULL);

            memcpy(_DEVCTL_DATA(msg->i), &result, sizeof(result));

            msg->o.ret_val = EOK;
            msg->o.nbytes = sizeof(result);

            return _RESMGR_PTR(
                ctp,
                &msg->o,
                sizeof(msg->o) + sizeof(result));
        }

        default:
            return ENOSYS;
    }
}


int main(int argc, char **argv)
{
    (void)argc;

    resmgr_attr_t resmgr_attr;
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    int id;

    /* Создаём интерфейс диспетчеризации */
    if ((dpp = dispatch_create()) == NULL) {
        fprintf(stderr, "%s: Unable to allocate dispatch handle.\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    memset(&resmgr_attr, 0, sizeof resmgr_attr);
    resmgr_attr.nparts_max = 1;
    resmgr_attr.msg_max_size = 2048;

    /* Инициализируем функции обработки */
    iofunc_func_init(
        _RESMGR_CONNECT_NFUNCS,
        &connect_funcs,
        _RESMGR_IO_NFUNCS,
        &io_funcs);

    /* Подключаем собственный обработчик devctl */
    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFNAM | 0666, 0, 0);

    /* Регистрируем устройство */
    id = resmgr_attach(
        dpp,
        &resmgr_attr,
        "/dev/cryptobbs",
        _FTYPE_ANY,
        0,
        &connect_funcs,
        &io_funcs,
        &attr);

    if (id == -1) {
        fprintf(stderr, "%s: Unable to attach name.\n", argv[0]);
        return EXIT_FAILURE;
    }

    puts("[SERVER] /dev/cryptobbs registered");
    fflush(stdout);

    ctp = dispatch_context_alloc(dpp);

    if (ctp == NULL) {
        fprintf(stderr, "[SERVER] Unable to allocate context\n");
        return EXIT_FAILURE;
    }

    /* Основной цикл обработки сообщений */
    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            fprintf(stderr, "[SERVER] dispatch_block error\n");
            return EXIT_FAILURE;
        }

        dispatch_handler(ctp);
    }

    return EXIT_SUCCESS;
}
