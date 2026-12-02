// ph Browser customization.
#ifndef COMPONENTS_PH_ACTIVATION_DEVICE_KEY_H_
#define COMPONENTS_PH_ACTIVATION_DEVICE_KEY_H_

#include <optional>
#include <string>
#include <string_view>

namespace crypto {
class UnexportableSigningKey;
}

namespace ph_activation {

std::optional<std::string> GenerateDemoKey(std::string installation_id);
std::optional<std::string> SignDemoProof(std::string installation_id,
                                        std::string wrapped_key,
                                        std::string method,
                                        std::string target,
                                        std::string nonce,
                                        std::string token);

// On macOS this is an application label used to locate a Secure Enclave key.
std::optional<std::string> GenerateKey(std::string_view installation_id);
void DeleteKey(std::string installation_id, std::string key_label);

// Assembles a standard DPoP proof using an injected signing key. Called only on
// the native signing sequence.
std::optional<std::string> SignProofWithKey(crypto::UnexportableSigningKey& key,
                                            std::string_view method,
                                            std::string_view target,
                                            std::string_view nonce,
                                            std::string_view token);
std::optional<std::string> SignProof(std::string installation_id,
                                     std::string key_label, std::string method,
                                     std::string target, std::string nonce,
                                     std::string token);

}  // namespace ph_activation
#endif  // COMPONENTS_PH_ACTIVATION_DEVICE_KEY_H_
