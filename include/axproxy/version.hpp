#pragma once

namespace axproxy {

#ifdef AXPROXY_VERSION_STRING
inline constexpr const char* kVersion = AXPROXY_VERSION_STRING;
#else
inline constexpr const char* kVersion = "dev";
#endif

} // namespace axproxy
