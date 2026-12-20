// nfsc shim for Xenia's configuration variables: plain globals with their default values (no config
// file, no command line). Settings the recompiled game needs differently are changed in nfsc's glue.
#ifndef XENIA_CVAR_H_
#define XENIA_CVAR_H_

#include <cstdint>
#include <filesystem>
#include <string>

namespace cvar {
// Lets code written for Xenia's `ACCESS_CVar(x).ResetConfigValueToDefault()` compile.
struct NoConfigVar {
  void ResetConfigValueToDefault() {}
};
}  // namespace cvar

#define XE_SHIM_DEFINE_CVAR(type, name, default_value) \
  namespace cvars {                                    \
  type name = default_value;                           \
  }                                                    \
  namespace cv {                                       \
  [[maybe_unused]] static cvar::NoConfigVar cv_##name; \
  }

#define DEFINE_bool(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(bool, name, default_value)
#define DEFINE_int32(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(int32_t, name, default_value)
#define DEFINE_uint32(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(uint32_t, name, default_value)
#define DEFINE_uint64(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(uint64_t, name, default_value)
#define DEFINE_int64(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(int64_t, name, default_value)
#define DEFINE_double(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(double, name, default_value)
#define DEFINE_string(name, default_value, description, category) XE_SHIM_DEFINE_CVAR(std::string, name, default_value)
#define DEFINE_path(name, default_value, description, category) \
  XE_SHIM_DEFINE_CVAR(std::filesystem::path, name, default_value)
#define DEFINE_transient_bool(name, default_value, description, category) DEFINE_bool(name, default_value, description, category)
#define DEFINE_transient_string(name, default_value, description, category) \
  DEFINE_string(name, default_value, description, category)
#define DEFINE_transient_path(name, default_value, description, category) \
  DEFINE_path(name, default_value, description, category)
#define CmdVar(name, default_value, description) XE_SHIM_DEFINE_CVAR(std::string, name, default_value)

#define DECLARE_CVar(name, type) \
  namespace cvars {              \
  extern type name;              \
  }
#define DECLARE_bool(name) DECLARE_CVar(name, bool)
#define DECLARE_int32(name) DECLARE_CVar(name, int32_t)
#define DECLARE_uint32(name) DECLARE_CVar(name, uint32_t)
#define DECLARE_uint64(name) DECLARE_CVar(name, uint64_t)
#define DECLARE_int64(name) DECLARE_CVar(name, int64_t)
#define DECLARE_double(name) DECLARE_CVar(name, double)
#define DECLARE_string(name) DECLARE_CVar(name, std::string)
#define DECLARE_path(name) DECLARE_CVar(name, std::filesystem::path)

#define ACCESS_CVar(name) (cv::cv_##name)
#define OVERRIDE_CVar(name, type, value) (cvars::name = (value))
#define OVERRIDE_bool(name, value) OVERRIDE_CVar(name, bool, value)
#define OVERRIDE_int32(name, value) OVERRIDE_CVar(name, int32_t, value)
#define OVERRIDE_uint32(name, value) OVERRIDE_CVar(name, uint32_t, value)
#define OVERRIDE_uint64(name, value) OVERRIDE_CVar(name, uint64_t, value)
#define OVERRIDE_double(name, value) OVERRIDE_CVar(name, double, value)
#define OVERRIDE_string(name, value) OVERRIDE_CVar(name, std::string, value)
#define OVERRIDE_path(name, value) OVERRIDE_CVar(name, std::filesystem::path, value)

// Default-value upgrades only matter for saved configs.
#define UPDATE_from_any(name, year, month, day, utc_hour)
#define UPDATE_CVar(name, year, month, day, utc_hour, old_default_value, type)
#define UPDATE_from_bool(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_int32(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_uint32(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_uint(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_uint64(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_double(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_string(name, year, month, day, utc_hour, old_default_value)
#define UPDATE_from_path(name, year, month, day, utc_hour, old_default_value)

#endif
