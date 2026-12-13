// SHA-1 (FIPS 180-4) and base64 (RFC 4648), for the WebSocket handshake
// (RFC 6455: Sec-WebSocket-Accept). SHA-1 is not used for security here; the
// protocol fixes it. Kept small so the ALE side needs no OpenSSL.
#pragma once

#include <string>

namespace pna {

// The 20 raw bytes of the SHA-1 digest of `data`.
std::string sha1(const std::string& data);
// Lower-case hex of sha1(data).
std::string sha1_hex(const std::string& data);
// Standard base64 with padding.
std::string base64_encode(const std::string& bytes);
// Strict base64 with padding: false on any character outside the alphabet,
// bad padding, or a length that is not a multiple of 4.
bool base64_decode(const std::string& text, std::string* out);

}  // namespace pna
