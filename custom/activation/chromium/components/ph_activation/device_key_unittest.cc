// ph Browser customization.
#include "components/ph_activation/device_key.h"

#include <array>
#include <string_view>

#include "base/base64url.h"
#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/strings/string_split.h"
#include "base/time/time.h"
#include "base/values.h"
#include "crypto/ecdsa_utils.h"
#include "crypto/hash.h"
#include "crypto/keypair.h"
#include "crypto/scoped_fake_unexportable_key_provider.h"
#include "crypto/sign.h"
#include "crypto/unexportable_key.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ph_activation {
namespace {

TEST(DeviceKeyTest, SignsTheMethodTargetNonceAndAccessToken) {
  crypto::ScopedFakeUnexportableKeyProvider use_fake;
  auto provider = crypto::GetUnexportableKeyProvider({});
  const std::array algorithms = {crypto::sign::SignatureKind::ECDSA_SHA256};
  auto key = provider->GenerateSigningKeySlowly(algorithms);
  ASSERT_TRUE(key);
  constexpr char target[] = "https://ph.example/api/v2/browser/devices/me";
  auto proof = SignProofWithKey(*key, "GET", target, "test-server-nonce",
                                "test-access-token");
  ASSERT_TRUE(proof);
  auto parts = base::SplitStringPiece(*proof, ".", base::KEEP_WHITESPACE,
                                      base::SPLIT_WANT_ALL);
  ASSERT_EQ(parts.size(), 3u);

  std::string header;
  std::string payload;
  ASSERT_TRUE(base::Base64UrlDecode(
      parts[0], base::Base64UrlDecodePolicy::DISALLOW_PADDING, &header));
  ASSERT_TRUE(base::Base64UrlDecode(
      parts[1], base::Base64UrlDecodePolicy::DISALLOW_PADDING, &payload));
  auto protected_header =
      base::JSONReader::ReadDict(header, base::JSON_PARSE_RFC);
  auto claims = base::JSONReader::ReadDict(payload, base::JSON_PARSE_RFC);
  ASSERT_TRUE(protected_header);
  ASSERT_TRUE(claims);
  EXPECT_EQ(*protected_header->FindString("typ"), "dpop+jwt");
  EXPECT_EQ(*protected_header->FindString("alg"), "ES256");
  EXPECT_FALSE(protected_header->FindDict("jwk")->contains("d"));
  EXPECT_EQ(*claims->FindString("htm"), "GET");
  EXPECT_EQ(*claims->FindString("htu"), target);
  EXPECT_EQ(*claims->FindString("nonce"), "test-server-nonce");
  EXPECT_TRUE(claims->FindInt("iat"));
  std::string ath;
  base::Base64UrlEncode(crypto::hash::Sha256("test-access-token"),
                        base::Base64UrlEncodePolicy::OMIT_PADDING, &ath);
  EXPECT_EQ(*claims->FindString("ath"), ath);

  auto raw = base::Base64UrlDecode(
      parts[2], base::Base64UrlDecodePolicy::DISALLOW_PADDING);
  ASSERT_TRUE(raw);
  ASSERT_EQ(raw->size(), 64u);
  auto pub = crypto::keypair::PublicKey::FromSubjectPublicKeyInfo(
      key->GetSubjectPublicKeyInfo());
  ASSERT_TRUE(pub);
  auto der = crypto::ConvertEcdsaRawSignatureToDer(*pub, *raw);
  ASSERT_TRUE(der);
  EXPECT_TRUE(crypto::sign::Verify(
      crypto::sign::SignatureKind::ECDSA_SHA256, *pub,
      base::as_byte_span(std::string_view(*proof).substr(0, proof->rfind('.'))),
      *der));

  auto retry = SignProofWithKey(*key, "GET", target, "test-server-nonce",
                                "test-access-token");
  ASSERT_TRUE(retry);
  EXPECT_NE(proof->substr(0, proof->rfind('.')),
            retry->substr(0, retry->rfind('.')));
}

}  // namespace
}  // namespace ph_activation
