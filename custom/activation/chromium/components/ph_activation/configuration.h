// ph Browser customization.
#ifndef COMPONENTS_PH_ACTIVATION_CONFIGURATION_H_
#define COMPONENTS_PH_ACTIVATION_CONFIGURATION_H_

#include <optional>
#include <string>
#include <string_view>

#include "base/time/time.h"
#include "base/values.h"

namespace ph_activation {

inline constexpr size_t kMaxConfigurationResponseSize = 768 * 1024;

struct Configuration {
  int version;
  int keyset_version;
  std::string revision;
  std::string manifest;
  std::string etag;
  base::Time issued;
  base::Time expires;
  base::DictValue home;
};

// Verifies signatures and the document itself. Keeping time checks separate
// allows an expired local document to still establish the rollback floor.
std::optional<Configuration> VerifyConfiguration(
    const base::DictValue& envelope,
    std::string_view root,
    std::string_view installation);

}  // namespace ph_activation
#endif  // COMPONENTS_PH_ACTIVATION_CONFIGURATION_H_
