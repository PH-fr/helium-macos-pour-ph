// ph Browser customization.
#include "components/ph_activation/activation_service.h"

#include "base/base64url.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/json/json_writer.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "components/ph_activation/buildflags.h"
#include "components/ph_activation/configuration.h"
#include "components/prefs/testing_pref_service.h"
#include "crypto/keypair.h"
#include "crypto/sign.h"
#include "net/http/http_response_headers.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/cpp/weak_wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "services/network/test/test_url_loader_factory.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ph_activation {
namespace {

constexpr char kInstallation[] = "ab7a0109-1c08-45c6-9a8c-5abcb26fb0fa";
constexpr char kRevision[] = "80c7aa5b-b9a2-4c4d-ae98-921a3c63a272";
constexpr char kNonce[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

std::string Encode(base::span<const uint8_t> value) {
  std::string encoded;
  base::Base64UrlEncode(value, base::Base64UrlEncodePolicy::OMIT_PADDING,
                        &encoded);
  return encoded;
}

std::string EncodeJson(base::DictValue document) {
  return Encode(base::as_byte_span(*base::WriteJson(document)));
}

std::string Sign(const crypto::keypair::PrivateKey& key, std::string_view type,
                 std::string_view id, base::DictValue payload) {
  const auto header = EncodeJson(base::DictValue()
                                     .Set("alg", "Ed25519")
                                     .Set("typ", type)
                                     .Set("kid", id));
  const auto message = header + "." + EncodeJson(std::move(payload));
  return message + "." + Encode(crypto::sign::Sign(
      crypto::sign::ED25519, key, base::as_byte_span(message)));
}

class SignedConfiguration {
 public:
  std::string root() const { return Encode(root_.ToEd25519PublicKey()); }

  base::DictValue Envelope(int version, std::string_view audience = kInstallation,
                            std::string_view link = "https://ph.fr/") const {
    const int now = issued_;
    const auto manifest = base::DictValue()
        .Set("schema_version", 1)
        .Set("version", 1)
        .Set("nbf", now - 300)
        .Set("exp", now + 86400)
        .Set("keys", base::ListValue().Append(base::DictValue()
            .Set("kid", "portal")
            .Set("x", Encode(online_.ToEd25519PublicKey()))));
    auto links = base::ListValue().Append(base::DictValue()
        .Set("id", "contact")
        .Set("name", "Contacter ph")
        .Set("description", base::Value())
        .Set("url", link));
    auto dashboard = base::DictValue()
        .Set("schema_version", 1)
        .Set("min_portal", "1.0.0")
        .Set("theme", base::DictValue().Set("accent", "#234ABC"))
        .Set("announcements", base::ListValue())
        .Set("sources", base::DictValue().Set("national", kRevision))
        .Set("pages", base::ListValue().Append(base::DictValue()
            .Set("id", "accueil")
            .Set("title", "Accueil")
            .Set("items", base::ListValue().Append(base::DictValue()
                .Set("id", "services")
                .Set("type", "shortcuts")
                .Set("title", "Services")
                .Set("size", 2)
                .Set("height", 1)
                .Set("mode", "fixed")
                .Set("origin", "national")
                .Set("links", std::move(links))))));
    auto document = base::DictValue()
        .Set("schema_version", 1)
        .Set("keyset_version", 1)
        .Set("aud", audience)
        .Set("revision", kRevision)
        .Set("version", version)
        .Set("iat", now)
        .Set("exp", now + 3600)
        .Set("pharmacy", base::DictValue().Set("id", "1").Set("name", "Pharmacie test"))
        .Set("groups", base::ListValue())
        .Set("dashboard", std::move(dashboard));
    return base::DictValue()
        .Set("key_manifest", Sign(root_, "ph-configuration-keys+jws",
                                 "ph-configuration-root", manifest.Clone()))
        .Set("signed_configuration", Sign(online_, "ph-configuration+jws",
                                         "portal", std::move(document)));
  }

 private:
  const int issued_ = static_cast<int>(base::Time::Now().InSecondsFSinceUnixEpoch());
  crypto::keypair::PrivateKey root_ = crypto::keypair::PrivateKey::GenerateEd25519();
  crypto::keypair::PrivateKey online_ = crypto::keypair::PrivateKey::GenerateEd25519();
};

class ActivationServiceTest : public testing::Test {
 protected:
  ActivationServiceTest() {
    ActivationService::RegisterPrefs(prefs_.registry());
  }

  bool Respond(std::string_view expected_path, net::HttpStatusCode status,
               std::string_view json, std::string_view nonce = {},
               std::string_view etag = {}, std::string_view catalog_version = {}) {
    environment_.RunUntilIdle();
    auto* pending = loader_.GetPendingRequest(0);
    if (!pending) {
      return false;
    }
    const GURL url = pending->request.url;
    EXPECT_EQ(url.path(), expected_path);
    EXPECT_TRUE(url.SchemeIs("https"));
    EXPECT_EQ(pending->request.credentials_mode,
              network::mojom::CredentialsMode::kOmit);
    EXPECT_EQ(pending->request.redirect_mode,
              network::mojom::RedirectMode::kError);
    if (!expected_path.ends_with("/challenge")) {
      EXPECT_TRUE(pending->request.headers.HasHeader("DPoP"));
    }
    if (expected_path.ends_with("/me") ||
        expected_path.ends_with("/heartbeat") ||
        expected_path.contains("/sidebar") ||
        expected_path.ends_with("/app-catalog") ||
        expected_path.ends_with("/domain-reputation") ||
        expected_path.contains("/configuration")) {
      EXPECT_TRUE(pending->request.headers.HasHeader("Authorization"));
    }
    if (!etag.empty()) {
      EXPECT_EQ(pending->request.headers.GetHeader("If-None-Match"), etag);
    }
    if (!catalog_version.empty()) {
      EXPECT_EQ(pending->request.headers.GetHeader("X-Ph-App-Catalog"), catalog_version);
    }
    auto head = network::CreateURLResponseHead(status);
    if (!nonce.empty()) {
      head->headers->AddHeader("DPoP-Nonce", nonce);
    }
    return loader_.SimulateResponseForPendingRequest(
        url, network::URLLoaderCompletionStatus(), std::move(head), json);
  }

  void ActivatedIdentity() {
    prefs_.SetDict("ph.activation.installation", base::DictValue()
                       .Set("id", kInstallation).Set("key_label", "test").Set("status", 2));
  }

  void RespondToAuthenticatedHeartbeat(bool sidebar = false) {
    ASSERT_TRUE(Respond(
        "/api/v2/browser/devices/challenge", net::HTTP_OK,
        R"({"challenge_id":"b47713c4-0675-457b-a219-5a37f434d263"})", kNonce));
    ASSERT_TRUE(Respond(
        "/api/v2/browser/devices/token", net::HTTP_OK,
        R"({"access_token":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","token_type":"DPoP","expires_in":300})"));
    ASSERT_TRUE(Respond(
        "/api/v2/browser/devices/me", net::HTTP_OK,
        sidebar
            ? R"({"installation_id":"ab7a0109-1c08-45c6-9a8c-5abcb26fb0fa","pharmacy":{"id":1,"name":"Pharmacie test"},"groups":[],"capabilities":["sidebar:read"]})"
            : R"({"installation_id":"ab7a0109-1c08-45c6-9a8c-5abcb26fb0fa","pharmacy":{"name":"Pharmacie test"},"groups":[]})"));
    ASSERT_TRUE(Respond("/api/v2/browser/devices/heartbeat", net::HTTP_NO_CONTENT, ""));
  }

  base::test::TaskEnvironment environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  TestingPrefServiceSimple prefs_;
  network::TestURLLoaderFactory loader_;
};

TEST_F(ActivationServiceTest, UsesPharmacySidebarCacheAndQueuesCatalog) {
  ActivatedIdentity();
  constexpr auto kSidebar = "/api/v2/browser/devices/sidebar";
  constexpr auto kCatalog = "/api/v2/browser/devices/app-catalog";
  {
    ActivationService service(
        &prefs_, loader_.GetSafeWeakWrapper(), {}, {},
        base::BindRepeating([](std::string, std::string, std::string,
                               std::string, std::string, std::string)
                                -> std::optional<std::string> {
          return "test-dpop-proof";
        }));
    RespondToAuthenticatedHeartbeat(true);
    base::test::TestFuture<std::optional<base::DictValue>> catalog;
    service.FetchAppCatalog(catalog.GetCallback());
    ASSERT_TRUE(Respond(
        kSidebar, net::HTTP_OK,
        R"({"pharmacy_id":"1","services":[{"id":"home","name":"Accueil","url":"ph://ph-home/"}],"apps":[]})", {}, {}, "2"));
    ASSERT_TRUE(Respond(
        kCatalog, net::HTTP_OK,
        R"({"apps":[{"id":"agenda","name":"Agenda","url":"https://calendar.example/","category":"Productivite","category_id":"productivity","collection_id":"office","icon_filename":null,"icon_url":null}],"categories":[{"id":"productivity","name":"Productivite"}],"collections":[{"id":"office","name":"Office"}]})", {}, {}, "3"));
    ASSERT_TRUE(catalog.Get());
    EXPECT_EQ(catalog.Get()->FindList("collections")->size(), 1u);

    catalog.Clear();
    service.FetchAppCatalog(catalog.GetCallback());
    ASSERT_TRUE(Respond(kCatalog, net::HTTP_OK, R"({"apps":[]})", {}, {}, "3"));
    ASSERT_TRUE(Respond(
        kCatalog, net::HTTP_OK,
        R"({"apps":[{"id":"agenda","name":"Agenda","url":"https://calendar.example/","category":"Productivite","icon_filename":null,"icon_url":null}]})", {}, {}, "2"));
    ASSERT_TRUE(catalog.Get());
    EXPECT_EQ(catalog.Get()->FindList("apps")->size(), 1u);

    catalog.Clear();
    service.FetchAppCatalog(catalog.GetCallback());
    ASSERT_TRUE(Respond(kCatalog, net::HTTP_OK,
        R"({"apps":[{"id":"agenda","name":"Agenda","url":"https://calendar.example/","category":"Productivite","category_id":null,"collection_id":"missing","icon_filename":null,"icon_url":null}],"categories":[],"collections":[]})", {}, {}, "3"));
    EXPECT_FALSE(catalog.Get());

    base::test::TestFuture<std::optional<base::DictValue>> added;
    service.UpdateSidebarApp("agenda", true, added.GetCallback());
    ASSERT_TRUE(Respond(
        "/api/v2/browser/devices/sidebar/apps", net::HTTP_OK,
        R"({"pharmacy_id":"1","services":[],"apps":[{"id":"agenda","name":"Agenda","url":"https://calendar.example/","category":"Productivite"}]})", {}, {}, "2"));
    EXPECT_TRUE(added.Get().has_value());
    EXPECT_EQ(service.sidebar().FindList("apps")->size(), 1u);
  }
  ActivationService offline(&prefs_, loader_.GetSafeWeakWrapper(), {});
  EXPECT_TRUE(offline.HasSidebar());
  ASSERT_TRUE(offline.sidebar().FindList("apps"));
  EXPECT_EQ(offline.sidebar().FindList("apps")->size(), 1u);
}

TEST_F(ActivationServiceTest, LocalDevelopmentUsesTheNormalDeviceApi) {
  ActivatedIdentity();
  ActivationService service(
      &prefs_, loader_.GetSafeWeakWrapper(), {}, {},
      base::BindRepeating([](std::string, std::string, std::string,
                             std::string, std::string, std::string)
                              -> std::optional<std::string> {
        return "test-dpop-proof";
      }),
      std::string(), {}, /*demo=*/false, /*local=*/true);
  environment_.RunUntilIdle();
  EXPECT_EQ(service.GetState().FindBool("demo"), false);
  EXPECT_EQ(service.GetState().FindBool("local"), true);
  EXPECT_EQ(service.GetHomeSignInUrl(), GURL("http://127.0.0.1:8000/accueil"));
  const auto* pending = loader_.GetPendingRequest(0);
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->request.url,
            GURL("http://127.0.0.1:8000/api/v2/browser/devices/challenge"));
}

TEST_F(ActivationServiceTest,
       FreshInstallationRejectsInvalidInputWithoutNetwork) {
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {});
  EXPECT_TRUE(service.ShouldShowOnStartup());
  EXPECT_EQ(*service.GetState().FindString("screen"), "activation");
  service.Begin("wrong");
  EXPECT_EQ(*service.GetState().FindString("error"), "invalid_code");
  EXPECT_EQ(loader_.NumPending(), 0);
  service.Verify("123456");
  EXPECT_EQ(loader_.NumPending(), 0);
  EXPECT_FALSE(service.CanOpenSpace());
}

TEST_F(ActivationServiceTest, RevocationIsPersistedAndCanBeResetLocally) {
  prefs_.SetDict("ph.activation.installation",
                 base::DictValue().Set("status", 3));
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {});
  EXPECT_TRUE(service.ShouldShowOnStartup());
  EXPECT_EQ(*service.GetState().FindString("screen"), "revoked");
  EXPECT_FALSE(service.CanOpenSpace());
  service.Reset();
  EXPECT_EQ(*service.GetState().FindString("screen"), "activation");
  EXPECT_EQ(prefs_.GetDict("ph.activation.installation").FindInt("status"), 0);
}

TEST_F(ActivationServiceTest,
       MissingKeychainGroupStopsEnrollmentBeforeNetwork) {
  if (!std::string_view(BUILDFLAG(PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP)).empty()) {
    GTEST_SKIP() << "This build has a configured keychain access group.";
  }
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {});
  service.Begin("4983-BF-73");
  environment_.RunUntilIdle();
  const auto state = service.GetState();
  EXPECT_EQ(*state.FindString("error"), "keychain_not_configured");
  EXPECT_EQ(*state.FindString("screen"), "activation");
  EXPECT_EQ(state.FindBool("busy"), false);
  EXPECT_EQ(loader_.total_requests(), 0u);
  EXPECT_TRUE(prefs_.GetDict("ph.activation.installation").empty());
}

TEST_F(ActivationServiceTest,
       ActivatedInstallationKeepsOrdinaryStartupWhileOffline) {
  prefs_.SetDict("ph.activation.installation",
                 base::DictValue()
                     .Set("id", "ab7a0109-1c08-45c6-9a8c-5abcb26fb0fa")
                     .Set("key_label", "test")
                     .Set("status", 2));
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {});
  EXPECT_FALSE(service.ShouldShowOnStartup());
  environment_.RunUntilIdle();
  EXPECT_EQ(loader_.NumPending(), 1);
  EXPECT_TRUE(service.CanOpenSpace());
  EXPECT_FALSE(service.GetState().contains("key_label"));
  EXPECT_FALSE(service.GetState().contains("token"));
}

TEST_F(ActivationServiceTest, DownloadReputationIsScopedBoundedAndCancelable) {
  ActivatedIdentity();
  ActivationService service(
      &prefs_, loader_.GetSafeWeakWrapper(), {}, {},
      base::BindRepeating([](std::string, std::string, std::string, std::string,
                             std::string, std::string)
                              -> std::optional<std::string> {
        return "test-dpop-proof";
      }));
  RespondToAuthenticatedHeartbeat();
  environment_.RunUntilIdle();

  constexpr std::string_view kPath = "/api/v2/browser/devices/domain-reputation";
  using Result = std::optional<ActivationService::DomainReputation>;
  base::test::TestFuture<Result> score;
  for (const auto* host : {"127.0.0.1", "localhost", "files.internal",
                           "example.com/private"}) {
    EXPECT_FALSE(service.LookupDomainReputation(host, score.GetCallback()));
  }
  auto lookup = service.LookupDomainReputation("files.example.com.", score.GetCallback());
  ASSERT_TRUE(lookup);
  environment_.RunUntilIdle();
  ASSERT_EQ(loader_.NumPending(), 1);
  const auto* pending = loader_.GetPendingRequest(0);
  EXPECT_EQ(pending->request.method, "POST");
  EXPECT_EQ(network::GetUploadData(pending->request),
            R"({"host":"files.example.com"})");
  ASSERT_TRUE(Respond(
      kPath, net::HTTP_OK,
      R"({"host":"files.example.com","score":0,"classification":"dangerous","has_signals":true})"));
  environment_.RunUntilIdle();
  ASSERT_TRUE(score.Get());
  EXPECT_EQ(score.Get()->score, 0);
  EXPECT_EQ(score.Get()->classification,
            ActivationService::DomainReputation::Classification::kDangerous);

  base::test::TestFuture<Result> wrong_host;
  auto mismatched = service.LookupDomainReputation(
      "files.example.com", wrong_host.GetCallback());
  ASSERT_TRUE(Respond(
      kPath, net::HTTP_OK,
      R"({"host":"other.example.com","score":92,"classification":"favorable","has_signals":true})"));
  environment_.RunUntilIdle();
  EXPECT_EQ(wrong_host.Get(), std::nullopt);

  base::test::TestFuture<Result> canceled;
  auto abandoned =
      service.LookupDomainReputation("files.example.com", canceled.GetCallback());
  ASSERT_TRUE(abandoned);
  abandoned.RunAndReset();
  environment_.RunUntilIdle();
  EXPECT_EQ(loader_.NumPending(), 0);
  EXPECT_FALSE(canceled.IsReady());

  base::test::TestFuture<Result> timeout;
  auto slow = service.LookupDomainReputation("files.example.com", timeout.GetCallback());
  ASSERT_TRUE(slow);
  environment_.FastForwardBy(base::Milliseconds(1999));
  EXPECT_FALSE(timeout.IsReady());
  environment_.FastForwardBy(base::Milliseconds(1));
  EXPECT_TRUE(timeout.IsReady());
  EXPECT_EQ(timeout.Get(), std::nullopt);
  EXPECT_EQ(loader_.NumPending(), 0);
}

TEST_F(ActivationServiceTest,
       VerifiesSmsAuthenticatesAndHandlesServerRevocation) {
  constexpr char nonce[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
  bool notified = false;
  ActivationService service(
      &prefs_, loader_.GetSafeWeakWrapper(),
      base::BindRepeating([](bool* flag) { *flag = true; }, &notified),
      base::BindRepeating([](std::string) -> std::optional<std::string> {
        return "test-key-label";
      }),
      base::BindRepeating([](std::string, std::string, std::string, std::string,
                             std::string,
                             std::string) -> std::optional<std::string> {
        return "test-dpop-proof";
      }));

  service.Begin("4983-BF-73");
  ASSERT_TRUE(Respond(
      "/api/v2/browser/enrollment/start", net::HTTP_ACCEPTED,
      R"({"session_id":"80c7aa5b-b9a2-4c4d-ae98-921a3c63a272","masked_phone_suffix":"1234",
        "session_expires_at":"2035-12-01T12:20:00.000000Z",
        "otp_expires_at":"2035-12-01T12:05:00.000000Z",
        "resend_after":"2035-12-01T12:01:00.000000Z"})",
      nonce));
  environment_.RunUntilIdle();
  EXPECT_EQ(*service.GetState().FindString("screen"), "otp");
  EXPECT_EQ(*service.GetState().FindString("suffix"), "1234");
  EXPECT_FALSE(service.GetState().contains("session_id"));

  service.Verify("012345");
  const auto& stored = prefs_.GetDict("ph.activation.installation");
  const auto id = *stored.FindString("id");
  auto registration = base::WriteJson(
      base::DictValue().Set("installation_id", id).Set("key_generation", 1));
  ASSERT_TRUE(registration);
  ASSERT_TRUE(Respond("/api/v2/browser/enrollment/verify", net::HTTP_CREATED,
                      *registration));
  ASSERT_TRUE(Respond(
      "/api/v2/browser/devices/challenge", net::HTTP_OK,
      R"({"challenge_id":"b47713c4-0675-457b-a219-5a37f434d263"})", nonce));
  ASSERT_TRUE(Respond(
      "/api/v2/browser/devices/token", net::HTTP_OK,
      R"({"access_token":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","token_type":"DPoP","expires_in":300})"));
  auto identity = base::WriteJson(
      base::DictValue()
          .Set("installation_id", id)
          .Set("pharmacy", base::DictValue().Set("name", "Pharmacie test"))
          .Set("groups", base::ListValue()));
  ASSERT_TRUE(identity);
  ASSERT_TRUE(Respond("/api/v2/browser/devices/me", net::HTTP_OK, *identity));
  ASSERT_TRUE(
      Respond("/api/v2/browser/devices/heartbeat", net::HTTP_NO_CONTENT, ""));
  environment_.RunUntilIdle();
  EXPECT_TRUE(service.CanOpenSpace());
  EXPECT_EQ(*service.GetState().FindString("pharmacy"), "Pharmacie test");
  EXPECT_FALSE(service.GetState().contains("access_token"));
  EXPECT_EQ(prefs_.GetDict("ph.activation.installation").FindInt("status"), 2);

  // Fire the jittered refresh without advancing through its request timeout.
  environment_.AdvanceClock(base::Seconds(70));
  ASSERT_TRUE(Respond("/api/v2/browser/devices/me", net::HTTP_FORBIDDEN,
                      R"({"error":{"code":"device_revoked"}})"));
  environment_.RunUntilIdle();
  EXPECT_TRUE(notified);
  EXPECT_FALSE(service.CanOpenSpace());
  EXPECT_TRUE(service.ShouldShowOnStartup());
  EXPECT_EQ(*service.GetState().FindString("screen"), "revoked");
  EXPECT_EQ(prefs_.GetDict("ph.activation.installation").FindInt("status"), 3);
}

TEST_F(ActivationServiceTest, RejectsWrongAudienceTamperedSignatureAndUnsafeLink) {
  SignedConfiguration signed_config;
  auto envelope = signed_config.Envelope(1);
  EXPECT_TRUE(VerifyConfiguration(envelope, signed_config.root(), kInstallation));
  EXPECT_FALSE(VerifyConfiguration(envelope, signed_config.root(), kRevision));
  EXPECT_FALSE(VerifyConfiguration(
      signed_config.Envelope(1, kInstallation, "http://ph.fr/"),
      signed_config.root(), kInstallation));
  auto* document = envelope.FindString("signed_configuration");
  auto position = document->rfind('.') + 1;
  (*document)[position] = (*document)[position] == 'A' ? 'B' : 'A';
  EXPECT_FALSE(VerifyConfiguration(envelope, signed_config.root(), kInstallation));
}

TEST_F(ActivationServiceTest, UsesVerifiedCacheOfflineAndHidesExpiredContent) {
  SignedConfiguration signed_config;
  ActivatedIdentity();
  base::ScopedTempDir directory;
  ASSERT_TRUE(directory.CreateUniqueTempDir());
  auto cache_path = directory.GetPath().AppendASCII("ph-configuration.json");
  ASSERT_TRUE(base::WriteFile(cache_path, *base::WriteJson(signed_config.Envelope(2))));
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {}, {}, {},
                            signed_config.root(), cache_path);
  environment_.RunUntilIdle();
  EXPECT_EQ(service.GetHomeState().FindInt("version"), 2);
  EXPECT_EQ(*service.GetHomeState().FindString("status"), "ready");
  environment_.AdvanceClock(base::Hours(2));
  EXPECT_EQ(*service.GetHomeState().FindString("status"), "expired");
  EXPECT_FALSE(service.GetHomeState().contains("dashboard"));
}

TEST_F(ActivationServiceTest, CommitsBeforeReceiptAndKeepsConfigurationOnRollback) {
  SignedConfiguration signed_config;
  ActivatedIdentity();
  base::ScopedTempDir directory;
  ASSERT_TRUE(directory.CreateUniqueTempDir());
  auto cache_path = directory.GetPath().AppendASCII("ph-configuration.json");
  ActivationService service(&prefs_, loader_.GetSafeWeakWrapper(), {}, {},
      base::BindRepeating([](std::string, std::string, std::string, std::string,
                             std::string, std::string) -> std::optional<std::string> {
        return "test-dpop-proof";
      }), signed_config.root(), cache_path);
  ASSERT_NO_FATAL_FAILURE(RespondToAuthenticatedHeartbeat());
  auto envelope = signed_config.Envelope(3);
  const auto initial = VerifyConfiguration(envelope, signed_config.root(), kInstallation);
  ASSERT_TRUE(initial);
  ASSERT_TRUE(Respond("/api/v2/browser/devices/configuration", net::HTTP_OK,
                      *base::WriteJson(envelope)));
  environment_.RunUntilIdle();
  EXPECT_TRUE(base::PathExists(cache_path));
  EXPECT_EQ(service.GetHomeState().FindInt("version"), 3);
  ASSERT_TRUE(Respond("/api/v2/browser/devices/configuration/acknowledge",
                      net::HTTP_NO_CONTENT, ""));
  environment_.RunUntilIdle();
  environment_.AdvanceClock(base::Minutes(6));
  ASSERT_NO_FATAL_FAILURE(RespondToAuthenticatedHeartbeat());
  ASSERT_TRUE(Respond("/api/v2/browser/devices/configuration", net::HTTP_OK,
                      *base::WriteJson(signed_config.Envelope(2)), {},
                      "\"" + initial->etag + "\""));
  environment_.RunUntilIdle();
  EXPECT_EQ(service.GetHomeState().FindInt("version"), 3);
  EXPECT_EQ(loader_.NumPending(), 0);
  std::string stored;
  ASSERT_TRUE(base::ReadFileToString(cache_path, &stored));
  EXPECT_EQ(stored, *base::WriteJson(envelope));

  environment_.AdvanceClock(base::Seconds(80));
  ASSERT_TRUE(Respond(
      "/api/v2/browser/devices/me", net::HTTP_OK,
      R"({"installation_id":"ab7a0109-1c08-45c6-9a8c-5abcb26fb0fa","pharmacy":{"name":"Pharmacie test"},"groups":[]})"));
  ASSERT_TRUE(Respond("/api/v2/browser/devices/heartbeat", net::HTTP_NO_CONTENT, ""));
  ASSERT_TRUE(Respond("/api/v2/browser/devices/configuration",
                      net::HTTP_NOT_MODIFIED, "", {},
                      "\"" + initial->etag + "\""));
  environment_.RunUntilIdle();
  EXPECT_EQ(loader_.NumPending(), 0);
  EXPECT_EQ(service.GetHomeState().FindInt("version"), 3);
}

}  // namespace
}  // namespace ph_activation
