// The reply envelope every call carries (docs/api.md): "store_mode", the
// store the call was answered from, put last, and the expect_store check. The
// messaging core's ApiServer and the ALE side's AleApi both use it; a host
// with no message core has no training store, so it is always "real".
#pragma once

#include <string>

namespace pna {

// The reply with "store_mode":mode put last in it (ok stays first). A reply
// that is not one JSON object is passed on unchanged.
std::string with_store_mode(const std::string& reply, const char* mode);

// The refusal for a request that sent expect_store `expected` when the store
// in force is `mode`: nothing was done. Already carries store_mode.
std::string store_mismatch_reply(const std::string& expected, const char* mode);

}  // namespace pna
