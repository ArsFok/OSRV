#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include <devctl.h>

#include "include/otp_dev.h"


/*
 * Demonstration LCG parameters.
 *
 * The repository did not contain the exact constants from the earlier
 * LCG exercise. Replace these four values with the values required by
 * the instructor, if they differ.
 *
 * X(n + 1) = (1103515245 * X(n) + 12345) mod 2^31
 */
static const uint32_t LCG_SEED = 1U;
static const uint32_t LCG_A = 1103515245U;
static const uint32_t LCG_C = 12345U;
static const uint32_t LCG_M = 2147483648U;

static int read_input_file(const char *path, otp::OtpContext *context)
{
    FILE *input = fopen(path, "rb");
    if (input == NULL) {
        perror("[CLIENT] cannot open input file");
        return -1;
    }

    size_t bytes_read = fread(
        context->data,
        1,
        otp::OTP_MAX_DATA_SIZE,
        input);

    if (ferror(input)) {
        perror("[CLIENT] error reading input file");
        fclose(input);
        return -1;
    }

    /*
     * Read one additional byte to distinguish a 1024-byte file from
     * a file that exceeds the protocol limit.
     */
    int extra = fgetc(input);
    if (extra != EOF) {
        fprintf(stderr,
                "[CLIENT] input file exceeds the %u-byte limit\n",
                (unsigned int)otp::OTP_MAX_DATA_SIZE);
        fclose(input);
        return -1;
    }

    if (ferror(input)) {
        perror("[CLIENT] error checking input file size");
        fclose(input);
        return -1;
    }

    if (fclose(input) != 0) {
        perror("[CLIENT] cannot close input file");
        return -1;
    }

    context->data_size = (uint32_t)bytes_read;
    return 0;
}

static int write_output_file(const char *path, const otp::OtpContext *context)
{
    FILE *output = fopen(path, "wb");
    if (output == NULL) {
        perror("[CLIENT] cannot open output file");
        return -1;
    }

    size_t bytes_written = fwrite(
        context->data,
        1,
        context->data_size,
        output);

    if (bytes_written != context->data_size) {
        perror("[CLIENT] error writing output file");
        fclose(output);
        return -1;
    }

    if (fclose(output) != 0) {
        perror("[CLIENT] cannot close output file");
        return -1;
    }

    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr,
                "Usage: %s <input_file> <output_file>\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    otp::OtpContext context;
    memset(&context, 0, sizeof(context));

    context.lcg.seed = LCG_SEED;
    context.lcg.a = LCG_A;
    context.lcg.c = LCG_C;
    context.lcg.m = LCG_M;

    if (read_input_file(argv[1], &context) != 0)
        return EXIT_FAILURE;

    printf("[CLIENT] Read %u bytes from '%s'\n",
           (unsigned int)context.data_size,
           argv[1]);

    int device_fd = open("/dev/cryptotp", O_RDWR);
    if (device_fd == -1) {
        perror("[CLIENT] open /dev/cryptotp");
        return EXIT_FAILURE;
    }

    int error = devctl(
        device_fd,
        CYPHER_TEXT,
        &context,
        sizeof(context),
        NULL);

    if (error != EOK) {
        fprintf(stderr,
                "[CLIENT] CYPHER_TEXT failed: %s\n",
                strerror(error));
        close(device_fd);
        return EXIT_FAILURE;
    }

    if (close(device_fd) != 0) {
        perror("[CLIENT] close /dev/cryptotp");
        return EXIT_FAILURE;
    }

    if (write_output_file(argv[2], &context) != 0)
        return EXIT_FAILURE;

    printf("[CLIENT] Wrote %u transformed bytes to '%s'\n",
           (unsigned int)context.data_size,
           argv[2]);

    return EXIT_SUCCESS;
}
