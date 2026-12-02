// ph Browser customization.
#include "components/ph_activation/device_key.h"

#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "base/base64url.h"
#include "base/containers/span.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "build/build_config.h"
#include "components/ph_activation/buildflags.h"
#include "crypto/ecdsa_utils.h"
#include "crypto/hash.h"
#include "crypto/keypair.h"
#include "crypto/unexportable_key.h"
#include "net/device_bound_sessions/jwk_utils.h"

namespace ph_activation {
namespace {

constexpr auto kAlgorithm = crypto::sign::SignatureKind::ECDSA_SHA256;

std::string Tag(std::string_view installation_id) {
  return base::StrCat({"fr.ph.browser.activation.", installation_id});
}

std::unique_ptr<crypto::UnexportableKeyProvider> Provider(
    std::string_view installation_id) {
#if BUILDFLAG(IS_MAC)
  std::string group = BUILDFLAG(PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP);
  if (group.empty() ||
      !base::Uuid::ParseLowercase(installation_id).is_valid()) {
    return nullptr;
  }
  crypto::UnexportableKeyProvider::Config config;
  config.keychain_access_group = std::move(group);
  config.application_tag = Tag(installation_id);
  return crypto::GetUnexportableKeyProvider(config);
#else
  return nullptr;
#endif
}

std::optional<std::vector<uint8_t>> DecodeLabel(std::string_view value) {
  // SecKey's application label is the SHA-1 hash of the public key.
  auto bytes = base::Base64UrlDecode(
      value, base::Base64UrlDecodePolicy::DISALLOW_PADDING);
  if (!bytes || bytes->size() != 20u) {
    return std::nullopt;
  }
  return bytes;
}

std::unique_ptr<crypto::UnexportableSigningKey> FindKey(
    crypto::StatefulUnexportableKeyProvider& provider,
    std::string_view installation_id, const std::vector<uint8_t>& label) {
  auto keys = provider.GetAllKeysSlowly();
  if (!keys) {
    return nullptr;
  }
  const auto expected_tag = Tag(installation_id);
  for (auto& key : *keys) {
    const auto* stateful = key->AsStatefulKey();
    if (key->IsHardwareBacked() && stateful &&
        stateful->GetKeyTag() == expected_tag &&
        key->GetWrappedKey() == label) {
      return std::move(key);
    }
  }
  return nullptr;
}

std::string Encode(base::span<const uint8_t> bytes) {
  std::string encoded;
  base::Base64UrlEncode(bytes, base::Base64UrlEncodePolicy::OMIT_PADDING,
                        &encoded);
  return encoded;
}

}  // namespace

std::optional<std::string> GenerateDemoKey(std::string) {
  auto provider = crypto::GetSoftwareUnsecureUnexportableKeyProvider();
  const std::array algorithms = {kAlgorithm};
  auto key = provider->GenerateSigningKeySlowly(algorithms);
  return key ? std::make_optional(Encode(key->GetWrappedKey())) : std::nullopt;
}

std::optional<std::string> SignDemoProof(std::string,
                                        std::string wrapped_key,
                                        std::string method,
                                        std::string target,
                                        std::string nonce,
                                        std::string token) {
  auto data = base::Base64UrlDecode(
      wrapped_key, base::Base64UrlDecodePolicy::DISALLOW_PADDING);
  if (!data) {
    return std::nullopt;
  }
  auto provider = crypto::GetSoftwareUnsecureUnexportableKeyProvider();
  auto key = provider->FromWrappedSigningKeySlowly(*data);
  return key ? SignProofWithKey(*key, method, target, nonce, token)
             : std::nullopt;
}

std::optional<std::string> GenerateKey(std::string_view installation_id) {
  auto provider = Provider(installation_id);
  if (!provider) {
    return std::nullopt;
  }
  const std::array algorithms = {kAlgorithm};
  auto key = provider->GenerateSigningKeySlowly(algorithms);
  if (!key || !key->IsHardwareBacked()) {
    return std::nullopt;
  }
  auto label = key->GetWrappedKey();
  return label.size() == 20u ? std::make_optional(Encode(label)) : std::nullopt;
}

void DeleteKey(std::string installation_id, std::string key_label) {
  auto provider = Provider(installation_id);
  auto label = DecodeLabel(key_label);
  if (!provider || !label) {
    return;
  }
  if (auto* stateful = provider->AsStatefulUnexportableKeyProvider();
      stateful && FindKey(*stateful, installation_id, *label)) {
    const std::array keys = {base::span<const uint8_t>(*label)};
    stateful->DeleteWrappedKeysSlowly(keys);
  }
}

std::optional<std::string> SignProofWithKey(crypto::UnexportableSigningKey& key,
                                            std::string_view method,
                                            std::string_view target,
                                            std::string_view nonce,
                                            std::string_view token) {
  auto public_key = crypto::keypair::PublicKey::FromSubjectPublicKeyInfo(
      key.GetSubjectPublicKeyInfo());
  if (!public_key || key.Algorithm() != kAlgorithm) {
    return std::nullopt;
  }
  auto jwk = net::device_bound_sessions::CreateJwk(*public_key);
  if (!jwk) {
    return std::nullopt;
  }
  auto header = base::WriteJson(base::DictValue()
                                    .Set("typ", "dpop+jwt")
                                    .Set("alg", "ES256")
                                    .Set("jwk", std::move(*jwk)));
  auto claims =
      base::DictValue()
          .Set("htm", method)
          .Set("htu", target)
          .Set("iat", std::floor(base::Time::Now().InSecondsFSinceUnixEpoch()))
          .Set("jti", base::Uuid::GenerateRandomV4().AsLowercaseString());
  if (!nonce.empty()) {
    claims.Set("nonce", nonce);
  }
  if (!token.empty()) {
    claims.Set("ath", Encode(crypto::hash::Sha256(token)));
  }
  auto payload = base::WriteJsonWithOptions(
      claims, base::JsonOptions::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION);
  if (!header || !payload) {
    return std::nullopt;
  }
  auto input = base::StrCat({Encode(base::as_byte_span(*header)), ".",
                             Encode(base::as_byte_span(*payload))});
  auto signature = key.SignSlowly(base::as_byte_span(input));
  auto raw =
      signature ? crypto::ConvertEcdsaDerSignatureToRaw(*public_key, *signature)
                : std::nullopt;
  if (!raw || raw->size() != 64u) {
    return std::nullopt;
  }
  return base::StrCat({input, ".", Encode(*raw)});
}

std::optional<std::string> SignProof(std::string installation_id,
                                     std::string key_label, std::string method,
                                     std::string target, std::string nonce,
                                     std::string token) {
  auto provider = Provider(installation_id);
  auto label = DecodeLabel(key_label);
  if (!provider || !label) {
    return std::nullopt;
  }
  auto* stateful = provider->AsStatefulUnexportableKeyProvider();
  auto key = stateful ? FindKey(*stateful, installation_id, *label) : nullptr;
  return key ? SignProofWithKey(*key, method, target, nonce, token)
             : std::nullopt;
}

}  // namespace ph_activation
