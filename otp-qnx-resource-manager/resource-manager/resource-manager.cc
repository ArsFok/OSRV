#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <devctl.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include <sys/types.h>
#include <unistd.h>
#include <sys/resmgr.h>

#include "include/otp_dev.h"

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

static int validate_context(const otp::OtpContext *context)
{
    if (context == NULL)
        return 0;

    if (context->data_size > otp::OTP_MAX_DATA_SIZE)
        return 0;

    /*
     * Keep all LCG values in the canonical range [0, m).
     * m must be greater than one to make the recurrence meaningful.
     */
    if (context->lcg.m < 2)
        return 0;

    if (context->lcg.seed >= context->lcg.m)
        return 0;

    if (context->lcg.a >= context->lcg.m)
        return 0;

    if (context->lcg.c >= context->lcg.m)
        return 0;

    return 1;
}

/*
 * Advance the LCG without 32-bit overflow.
 * Since state and a are less than m (a uint32_t), the product fits uint64_t.
 */
static uint32_t lcg_next(const otp::LcgParams *params, uint32_t state)
{
    uint64_t value =
        (uint64_t)params->a * (uint64_t)state + (uint64_t)params->c;

    return (uint32_t)(value % (uint64_t)params->m);
}

/*
 * Convert the current LCG state to one byte.
 * The state is scaled to the range [0, 255], rather than taking the
 * least-significant bits directly.
 */
static uint8_t lcg_byte(uint32_t state, uint32_t modulus)
{
    return (uint8_t)(((uint64_t)state * 256ULL) / (uint64_t)modulus);
}

/* Process one complete request in the resource-manager thread. */
static int io_devctl(
    resmgr_context_t *ctp,
    io_devctl_t *msg,
    RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);

    if (static_cast<uint32_t>(status) != static_cast<uint32_t>(_RESMGR_DEFAULT))
        return status;

    if (static_cast<uint32_t>(msg->i.dcmd) != static_cast<uint32_t>(CYPHER_TEXT))
        return ENOSYS;

    if (msg->i.nbytes != (int)sizeof(otp::OtpContext))
        return EINVAL;

    otp::OtpContext *context =
        reinterpret_cast<otp::OtpContext *>(_DEVCTL_DATA(msg->i));

    if (!validate_context(context)) {
        fprintf(stderr, "[SERVER] Invalid OTP context or LCG parameters\n");
        return EINVAL;
    }

    uint32_t state = context->lcg.seed;

    for (uint32_t i = 0; i < context->data_size; ++i) {
        state = lcg_next(&context->lcg, state);
        uint8_t key = lcg_byte(state, context->lcg.m);
        context->data[i] = (uint8_t)(context->data[i] ^ key);
    }

    msg->o.ret_val = EOK;
    msg->o.nbytes = sizeof(otp::OtpContext);

    printf("[SERVER] CYPHER_TEXT processed: %u bytes\n",
           (unsigned int)context->data_size);
    fflush(stdout);

    /*
     * For __DIOTF, the payload is both input and output. The transformed
     * OtpContext is returned immediately after the reply header.
     */

    return _RESMGR_PTR(
        ctp,
        &msg->o,
        sizeof(msg->o) + sizeof(otp::OtpContext)
    );
}

int main(int argc, char **argv)
{
    (void)argc;

    resmgr_attr_t resmgr_attributes;
    dispatch_t *dispatch_handle;
    dispatch_context_t *dispatch_context;
    int attach_id;

    dispatch_handle = dispatch_create();
    if (dispatch_handle == NULL) {
        fprintf(stderr, "%s: unable to create dispatch handle\n", argv[0]);
        return EXIT_FAILURE;
    }

    memset(&resmgr_attributes, 0, sizeof(resmgr_attributes));
    resmgr_attributes.nparts_max = 1;
    resmgr_attributes.msg_max_size = 2048;

    iofunc_func_init(
        _RESMGR_CONNECT_NFUNCS,
        &connect_funcs,
        _RESMGR_IO_NFUNCS,
        &io_funcs);

    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFNAM | 0666, 0, 0);

    attach_id = resmgr_attach(
        dispatch_handle,
        &resmgr_attributes,
        "/dev/cryptotp",
        _FTYPE_ANY,
        0,
        &connect_funcs,
        &io_funcs,
        &attr);

    if (attach_id == -1) {
        perror("[SERVER] resmgr_attach");
        return EXIT_FAILURE;
    }

    printf("[SERVER] /dev/cryptotp registered\n");
    fflush(stdout);

    dispatch_context = dispatch_context_alloc(dispatch_handle);
    if (dispatch_context == NULL) {
        fprintf(stderr, "[SERVER] unable to allocate dispatch context\n");
        return EXIT_FAILURE;
    }

    for (;;) {
        dispatch_context = dispatch_block(dispatch_context);
        if (dispatch_context == NULL) {
            fprintf(stderr, "[SERVER] dispatch_block failed\n");
            return EXIT_FAILURE;
        }

        if (dispatch_handler(dispatch_context) == -1) {
            fprintf(stderr, "[SERVER] dispatch_handler failed\n");
            return EXIT_FAILURE;
        }
    }

    return EXIT_SUCCESS;
}
