// ph Browser customization.
#include "components/ph_activation/activation_service.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "components/ph_activation/device_key.h"
#include "components/prefs/json_pref_store.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/pref_service_factory.h"
#include "crypto/scoped_fake_unexportable_key_provider.h"
#include "crypto/unexportable_key.h"
#include "net/base/net_errors.h"
#include "net/http/http_response_headers.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/cpp/weak_wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "services/network/test/test_url_loader_factory.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ph_activation {
namespace {

constexpr char kInstallPref[] = "ph.activation.installation";

class LaravelBridge {
 public:
  LaravelBridge()
      : in_(fdopen(3, "r")), out_(fdopen(4, "w")) {}

  std::optional<base::DictValue> Send(base::DictValue message) {
    auto value = base::WriteJson(message);
    if (!in_ || !out_ || !value ||
        fputs(value->c_str(), out_.get()) < 0 ||
        fputc('\n', out_.get()) == EOF || fflush(out_.get()) != 0) {
      return std::nullopt;
    }
    // The largest message is Laravel's bounded configuration response.
    std::string response(1024 * 1024, '\0');
    if (!fgets(response.data(), static_cast<int>(response.size()), in_.get())) {
      return std::nullopt;
    }
    return base::JSONReader::ReadDict(response.c_str(), base::JSON_PARSE_RFC, 16);
  }

 private:
  base::ScopedFILE in_;
  base::ScopedFILE out_;
};

class NativeLaravelIntegration : public testing::Test {
 protected:
  void SetUp() override {
    if (!base::CommandLine::ForCurrentProcess()->HasSwitch(
            "ph-native-integration")) {
      GTEST_SKIP() << "Run through ph.fr/tests/Integration/browser-device-native.php.";
    }
    ASSERT_TRUE(directory_.CreateUniqueTempDir());
  }

  std::optional<base::DictValue> Control(std::string_view command,
                                         std::string_view installation = {}) {
    return bridge_->Send(base::DictValue()
                             .Set("command", command)
                             .Set("installation", installation));
  }

  void Reply(std::string_view endpoint, int expected_status) {
    tasks_.RunUntilIdle();
    const std::string path = "/api/v2/browser/" + std::string(endpoint);
    const network::TestURLLoaderFactory::PendingRequest* pending = nullptr;
    for (int i = 0; i < loader_.NumPending(); ++i) {
      const auto* request = loader_.GetPendingRequest(i);
      if (request->request.url.path() == path) {
        pending = request;
        break;
      }
    }
    ASSERT_TRUE(pending);
    const auto& request = pending->request;
    ASSERT_TRUE(request.url.SchemeIs("https"));
    ASSERT_EQ(request.credentials_mode, network::mojom::CredentialsMode::kOmit);
    ASSERT_EQ(request.redirect_mode, network::mojom::RedirectMode::kError);
    auto response = bridge_->Send(
        base::DictValue().Set("url", request.url.spec())
            .Set("method", request.method)
            .Set("body", network::GetUploadData(request))
            .Set("dpop", request.headers.GetHeader("DPoP").value_or(""))
            .Set("authorization", request.headers.GetHeader("Authorization").value_or(""))
            .Set("etag", request.headers.GetHeader("If-None-Match").value_or(""))
            .Set("portal_schema", request.headers.GetHeader("X-Ph-Portal-Schema").value_or(""))
            .Set("portal_features", request.headers.GetHeader("X-Ph-Portal-Features").value_or(""))
            .Set("app_catalog", request.headers.GetHeader("X-Ph-App-Catalog").value_or("")));
    ASSERT_TRUE(response);
    const auto status = response->FindInt("status");
    ASSERT_EQ(status, expected_status) << endpoint;
    auto head = network::CreateURLResponseHead(
        static_cast<net::HttpStatusCode>(*status));
    for (const auto& [field, header] :
         {std::pair{"nonce", "DPoP-Nonce"}, std::pair{"etag", "ETag"}}) {
      if (const auto* value = response->FindString(field);
          value && !value->empty()) {
        head->headers->AddHeader(header, *value);
      }
    }
    ASSERT_TRUE(loader_.SimulateResponseForPendingRequest(
        request.url, network::URLLoaderCompletionStatus(), std::move(head),
        response->FindString("body") ? *response->FindString("body") : ""));
  }

  void Authenticate() {
    ASSERT_NO_FATAL_FAILURE(Reply("devices/challenge", 200));
    ASSERT_NO_FATAL_FAILURE(Reply("devices/token", 200));
    ASSERT_NO_FATAL_FAILURE(Reply("devices/me", 200));
    ASSERT_NO_FATAL_FAILURE(Reply("devices/heartbeat", 204));
    ASSERT_NO_FATAL_FAILURE(Reply("devices/sidebar", 200));
  }

  void Activate(std::string_view code) {
    service_->Begin(std::string(code));
    ASSERT_NO_FATAL_FAILURE(Reply("enrollment/start", 202));
    auto received = Control("sms");
    ASSERT_TRUE(received && received->FindString("otp"));
    ASSERT_EQ(*service_->GetState().FindString("screen"), "otp");
    EXPECT_EQ(*service_->GetState().FindString("suffix"), "5678");
    service_->Verify(*received->FindString("otp"));
    ASSERT_NO_FATAL_FAILURE(Reply("enrollment/verify", 201));
    ASSERT_NO_FATAL_FAILURE(Authenticate());
    ASSERT_NO_FATAL_FAILURE(Reply("devices/configuration", 200));
    ASSERT_NO_FATAL_FAILURE(Reply("devices/configuration/acknowledge", 204));
    tasks_.RunUntilIdle();
  }

  void Start(std::string root) {
    service_.reset();
    prefs_.reset();
    auto registry = base::MakeRefCounted<PrefRegistrySimple>();
    ActivationService::RegisterPrefs(registry.get());
    PrefServiceFactory factory;
    factory.set_user_prefs(base::MakeRefCounted<JsonPrefStore>(
        directory_.GetPath().AppendASCII("Local State")));
    prefs_ = factory.Create(registry);

    const auto keygen = base::BindRepeating(
        [](std::unique_ptr<crypto::UnexportableSigningKey>* key, std::string) {
          auto provider = crypto::GetUnexportableKeyProvider({});
          constexpr std::array kAlgorithms = {crypto::sign::ECDSA_SHA256};
          *key = provider->GenerateSigningKeySlowly(kAlgorithms);
          return *key ? std::optional<std::string>("integration-key") : std::nullopt;
        },
        &key_);
    const auto signer = base::BindRepeating(
        [](std::unique_ptr<crypto::UnexportableSigningKey>* key, std::string,
           std::string, std::string method, std::string target,
           std::string nonce, std::string token) -> std::optional<std::string> {
          return *key ? SignProofWithKey(**key, method, target, nonce, token)
                      : std::nullopt;
        },
        &key_);
    service_ = std::make_unique<ActivationService>(
        prefs_.get(), loader_.GetSafeWeakWrapper(), base::RepeatingClosure(),
        keygen, signer, std::move(root),
        directory_.GetPath().AppendASCII("ph-configuration.json"));
  }

  base::test::TaskEnvironment tasks_;
  network::TestURLLoaderFactory loader_;
  base::ScopedTempDir directory_;
  std::optional<LaravelBridge> bridge_;
  crypto::ScopedFakeUnexportableKeyProvider fake_provider_;
  std::unique_ptr<crypto::UnexportableSigningKey> key_;
  std::unique_ptr<PrefService> prefs_;
  std::unique_ptr<ActivationService> service_;
};

TEST_F(NativeLaravelIntegration, EnrollmentSignedConfigurationOfflineAndRevocation) {
  bridge_.emplace();
  auto setup = Control("issue");
  ASSERT_TRUE(setup && setup->FindString("code") && setup->FindString("root"));
  const std::string root = *setup->FindString("root");
  Start(root);
  ASSERT_NO_FATAL_FAILURE(Activate(*setup->FindString("code")));
  const auto& identity = prefs_->GetDict(kInstallPref);
  const auto* installation = identity.FindString("id");
  ASSERT_TRUE(installation);
  EXPECT_EQ(identity.size(), 3u);
  const std::string first_id = *installation;
  auto receipt = Control("receipt", first_id);
  ASSERT_TRUE(receipt);
  EXPECT_EQ(receipt->FindBool("applied"), true);
  const auto live = service_->GetHomeState();
  ASSERT_EQ(live.FindInt("version"), 1);
  ASSERT_TRUE(live.FindDict("pharmacy"));
  EXPECT_EQ(*live.FindDict("pharmacy")->FindString("name"), "Pharmacie du Théâtre");
  ASSERT_TRUE(live.FindList("groups"));
  EXPECT_EQ(live.FindList("groups")->size(), 2u);
  const auto* dashboard = live.FindDict("dashboard");
  ASSERT_TRUE(dashboard);
  EXPECT_EQ(dashboard->FindInt("schema_version"), 2);
  const auto* pages = dashboard->FindList("pages");
  ASSERT_TRUE(pages && pages->size() == 1u);
  const auto* items = (*pages)[0].GetDict().FindList("items");
  ASSERT_TRUE(items && items->size() == 2u);
  EXPECT_EQ(*(*items)[0].GetDict().FindString("type"), "announcement");
  const auto& clock = (*items)[1].GetDict();
  EXPECT_EQ(*clock.FindString("type"), "clock");
  ASSERT_TRUE(clock.FindDict("settings"));
  EXPECT_EQ(*clock.FindDict("settings")->FindString("timezone"), "America/Toronto");
  base::test::TestFuture<std::optional<ActivationService::HomeAuthorization>> home;
  service_->AuthorizeHomeRequest("GET", "", home.GetCallback());
  ASSERT_TRUE(home.Get());
  EXPECT_EQ(home.Get()->url.path(), "/accueil/donnees");
  const auto* notices = dashboard->FindList("announcements");
  ASSERT_TRUE(notices && notices->size() == 1u);
  const auto* notice_id = notices->front().GetDict().FindString("id");
  ASSERT_TRUE(notice_id);
  EXPECT_EQ(notices->front().GetDict().FindInt("revision"), 1);
  base::test::TestFuture<std::optional<ActivationService::HomeAuthorization>> reading;
  service_->AuthorizeHomeRequest("POST", "/annonces/" + *notice_id,
                                 reading.GetCallback());
  ASSERT_TRUE(reading.Get());
  EXPECT_EQ(reading.Get()->url.path(),
            "/api/v2/browser/devices/announcements/" + *notice_id +
                "/acknowledge");
  const auto confirmation = bridge_->Send(
      base::DictValue().Set("url", reading.Get()->url.spec())
          .Set("method", "POST")
          .Set("body", "{\"revision\":1}")
          .Set("dpop", reading.Get()->proof)
          .Set("authorization", "DPoP " + reading.Get()->token)
          .Set("etag", ""));
  ASSERT_TRUE(confirmation);
  EXPECT_EQ(confirmation->FindInt("status"), 200);
  ASSERT_TRUE(confirmation->FindString("body"));
  EXPECT_EQ(*confirmation->FindString("body"), "{\"confirmed\":true}");
  base::test::TestFuture<std::optional<ActivationService::HomeAuthorization>> forbidden;
  service_->AuthorizeHomeRequest("GET", "/meteo/../note", forbidden.GetCallback());
  EXPECT_FALSE(forbidden.Get());
  const auto cache = directory_.GetPath().AppendASCII("ph-configuration.json");
  EXPECT_TRUE(base::PathExists(cache));
  EXPECT_FALSE(service_->GetState().contains("token"));

  EXPECT_EQ(service_->sidebar().FindList("services")->size(), 1u);
  base::test::TestFuture<std::optional<base::DictValue>> catalog;
  service_->FetchAppCatalog(catalog.GetCallback());
  ASSERT_NO_FATAL_FAILURE(Reply("devices/app-catalog", 200));
  ASSERT_TRUE(catalog.Get());
  const auto& apps = *catalog.Get()->FindList("apps");
  const auto& categories = *catalog.Get()->FindList("categories");
  ASSERT_FALSE(categories.empty());
  EXPECT_EQ(*categories.front().GetDict().FindString("id"), "productivity");
  for (const auto& app : apps) {
    EXPECT_NE(*app.GetDict().FindString("id"), "spotify");
  }
  for (const auto& category : categories) {
    EXPECT_NE(*category.GetDict().FindString("id"), "musique");
  }
  const auto& collections = *catalog.Get()->FindList("collections");
  EXPECT_TRUE(std::ranges::any_of(collections, [](const auto& collection) {
    return *collection.GetDict().FindString("id") == "partenaires-sagitta";
  }));
  const auto acrobat = std::ranges::find_if(apps, [](const auto& app) {
    return *app.GetDict().FindString("id") == "acrobat";
  });
  ASSERT_NE(acrobat, apps.end());
  EXPECT_EQ(*acrobat->GetDict().FindString("category_id"), "productivity");
  EXPECT_EQ(*acrobat->GetDict().FindString("collection_id"), "adobe");
  base::test::TestFuture<std::optional<base::DictValue>> selected;
  service_->UpdateSidebarApp("acrobat", true, selected.GetCallback());
  ASSERT_NO_FATAL_FAILURE(Reply("devices/sidebar/apps", 200));
  ASSERT_TRUE(selected.Get());
  ASSERT_EQ(service_->sidebar().FindList("apps")->size(), 1u);
  const auto& pinned = service_->sidebar().FindList("apps")->front().GetDict();
  EXPECT_EQ(*pinned.FindString("icon_url"),
            "https://seven-cdn.s3.eu-west-par.io.cloud.ovh.net/media/app/acrobat.svg");

  {
    base::test::TestFuture<std::optional<ActivationService::DomainReputation>>
        reputation;
    auto lookup = service_->LookupDomainReputation("files.example.org",
                                                    reputation.GetCallback());
    ASSERT_TRUE(lookup);
    ASSERT_NO_FATAL_FAILURE(Reply("devices/domain-reputation", 200));
    ASSERT_TRUE(reputation.Get());
    EXPECT_EQ(reputation.Get()->score, 0);
    EXPECT_EQ(reputation.Get()->classification,
              ActivationService::DomainReputation::Classification::kDangerous);
    EXPECT_TRUE(reputation.Get()->has_signals);
  }

  // Restart the service with the same local identity while ph.fr is offline.
  Start(root);
  tasks_.RunUntilIdle();
  EXPECT_EQ(service_->GetHomeState(), live);
  ASSERT_EQ(service_->sidebar().FindList("apps")->size(), 1u);
  EXPECT_EQ(*service_->sidebar().FindList("apps")->front().GetDict().FindString("icon_filename"), "acrobat.svg");
  auto* pending = loader_.GetPendingRequest(0);
  ASSERT_TRUE(pending);
  ASSERT_TRUE(loader_.SimulateResponseForPendingRequest(
      pending->request.url, network::URLLoaderCompletionStatus(net::ERR_INTERNET_DISCONNECTED),
      network::mojom::URLResponseHead::New(), ""));
  tasks_.RunUntilIdle();
  EXPECT_TRUE(service_->CanOpenSpace());
  EXPECT_EQ(service_->GetHomeState(), live);

  // An authenticated server can still be temporarily unable to sign.
  auto suspended = Control("suspend_signing");
  ASSERT_TRUE(suspended);
  ASSERT_EQ(suspended->FindBool("ok"), true);
  Start(root);
  ASSERT_NO_FATAL_FAILURE(Authenticate());
  ASSERT_NO_FATAL_FAILURE(Reply("devices/configuration", 503));
  tasks_.RunUntilIdle();
  EXPECT_EQ(service_->GetHomeState(), live);
  EXPECT_EQ(loader_.NumPending(), 0);
  auto resumed = Control("resume_signing");
  ASSERT_TRUE(resumed);
  ASSERT_EQ(resumed->FindBool("ok"), true);

  Start(root);
  ASSERT_NO_FATAL_FAILURE(Authenticate());
  ASSERT_NO_FATAL_FAILURE(Reply("devices/configuration", 304));
  ASSERT_NO_FATAL_FAILURE(Reply("devices/configuration/acknowledge", 204));
  tasks_.RunUntilIdle();
  auto revoked = Control("revoke", first_id);
  ASSERT_TRUE(revoked);
  ASSERT_EQ(revoked->FindBool("revoked"), true);
  service_->Retry();
  ASSERT_NO_FATAL_FAILURE(Reply("devices/me", 403));
  tasks_.RunUntilIdle();
  EXPECT_FALSE(base::PathExists(cache));
  EXPECT_FALSE(service_->CanOpenSpace());
  EXPECT_TRUE(service_->sidebar().empty());
  EXPECT_EQ(*service_->GetState().FindString("screen"), "revoked");

  service_->Reset();
  EXPECT_EQ(*service_->GetState().FindString("screen"), "activation");
  auto reissued = Control("issue");
  ASSERT_TRUE(reissued && reissued->FindString("code"));
  ASSERT_NO_FATAL_FAILURE(Activate(*reissued->FindString("code")));
  const auto* reactivated = prefs_->GetDict(kInstallPref).FindString("id");
  ASSERT_TRUE(reactivated);
  EXPECT_NE(*reactivated, first_id);
  EXPECT_EQ(service_->GetHomeState().FindInt("version"), 1);
}

}  // namespace
}  // namespace ph_activation
