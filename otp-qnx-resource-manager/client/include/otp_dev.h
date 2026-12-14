#ifndef OTP_DEV_H_
#define OTP_DEV_H_

#include <stdint.h>
#include <devctl.h>

namespace otp {

enum {
    OTP_MAX_DATA_SIZE = 1024
};

/*
 * Linear congruential generator parameters:
 * X(n + 1) = (a * X(n) + c) mod m
 */
struct LcgParams {
    uint32_t seed;
    uint32_t a;
    uint32_t c;
    uint32_t m;
};

/*
 * CYPHER_TEXT request/response.
 *
 * Request:
 *   lcg       - LCG parameters
 *   data_size - number of valid bytes in data[]
 *   data      - plaintext bytes
 *
 * Response:
 *   data[]    - transformed bytes (XOR with generated key stream)
 */
struct OtpContext {
    LcgParams lcg;
    uint32_t data_size;
    uint8_t data[OTP_MAX_DATA_SIZE];
};

} // namespace otp

/*
 * Bidirectional command: client sends OtpContext and receives
 * the same structure with data[] transformed by the resource manager.
 */
#define CYPHER_TEXT __DIOTF(_DCMD_MISC, 1, otp::OtpContext)

#endif /* OTP_DEV_H_ */
