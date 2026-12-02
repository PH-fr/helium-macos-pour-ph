// ph Browser customization.
#include "components/ph_activation/activation_service.h"

#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <utility>

#include "base/base64url.h"
#include "base/command_line.h"
#include "base/containers/fixed_flat_map.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "base/uuid.h"
#include "base/version_info/version_info.h"
#include "build/build_config.h"
#include "components/ph_activation/buildflags.h"
#include "components/ph_activation/configuration.h"
#include "components/ph_activation/device_key.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "crypto/sha2.h"
#include "net/base/load_flags.h"
#include "net/base/url_util.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/url_constants.h"

namespace ph_activation {
namespace {

constexpr char kPref[] = "ph.activation.installation";
constexpr char kDemoPref[] = "ph.activation.demo_installation";
constexpr char kSidebarPref[] = "ph.sidebar";
constexpr char kDemoSidebarPref[] = "ph.demo_sidebar";
constexpr char kDemoOrigin[] = "http://127.0.0.1:8766";
constexpr size_t kMaxResponseSize = 16 * 1024;
constexpr char kDomainReputationPath[] =
    "/api/v2/browser/devices/domain-reputation";
constexpr base::TimeDelta kDomainReputationDeadline = base::Seconds(2);
constexpr net::BackoffEntry::Policy kBackoff = {
    0, 10'000, 2.0, 0.2, 5 * 60'000, -1, false,
};

constexpr net::NetworkTrafficAnnotationTag kTraffic =
    net::DefineNetworkTrafficAnnotation("ph_device_activation", R"(
      semantics {
        sender: "ph Browser activation and device service"
        description: "Validates a browser installation, reports its technical state, and syncs its pharmacy sidebar."
        trigger: "Activation, periodic updates, and opening or changing the pharmacy app catalog."
        data: "Activation code, verification code, installation ID, public-key proof, software metadata, and the identifier of an app explicitly added or removed."
        destination: WEBSITE
        internal {
          contacts { email: "contact@ph.fr" }
        }
        user_data {
          type: OTHER
        }
        last_reviewed: "2026-11-27"
      }
      policy {
        cookies_allowed: NO
        setting: "Reports are sent only for a browser activated by its pharmacy. The pharmacy can revoke the installation."
        policy_exception_justification: "This service is specific to the ph Browser distribution."
      })");

constexpr net::NetworkTrafficAnnotationTag kReputationTraffic =
    net::DefineNetworkTrafficAnnotation("ph_download_domain_reputation", R"(
      semantics {
        sender: "ph Browser download confirmation"
        description: "Fetches the ph reputation score for the host of a download."
        trigger: "A download confirmation is displayed in a regular profile of an activated ph Browser."
        data: "The normalized public hostname and the installation access token and proof."
        destination: WEBSITE
        internal {
          contacts { email: "contact@ph.fr" }
        }
        user_data {
          type: OTHER
        }
        last_reviewed: "2026-11-30"
      }
      policy {
        cookies_allowed: NO
        setting: "Only regular profiles of browsers activated by their pharmacy consult the service."
        policy_exception_justification: "This feature is specific to the ph Browser distribution."
      })");

class ReputationLookup {
 public:
  ReputationLookup(scoped_refptr<network::SharedURLLoaderFactory> factory,
                   GURL endpoint,
                   std::string host,
                   std::string token,
                   base::OnceCallback<bool()> token_current,
                   ActivationService::ReputationReply reply)
      : factory_(std::move(factory)),
        endpoint_(std::move(endpoint)),
        host_(std::move(host)),
        token_(std::move(token)),
        token_current_(std::move(token_current)),
        reply_(std::move(reply)) {}

  void Start(base::SequencedTaskRunner& key_tasks,
             base::OnceCallback<std::optional<std::string>()> sign) {
    deadline_.Start(FROM_HERE, kDomainReputationDeadline,
                    base::BindOnce(&ReputationLookup::Finish,
                                   weak_.GetWeakPtr(), std::nullopt));
    key_tasks.PostTaskAndReplyWithResult(
        FROM_HERE, std::move(sign),
        base::BindOnce(&ReputationLookup::Send, weak_.GetWeakPtr()));
  }

 private:
  void Send(std::optional<std::string> proof) {
    if (!proof || !std::move(token_current_).Run()) {
      Finish(std::nullopt);
      return;
    }

    auto body = base::WriteJson(base::DictValue().Set("host", host_));
    if (!body) {
      Finish(std::nullopt);
      return;
    }

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = endpoint_;
    request->method = "POST";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->redirect_mode = network::mojom::RedirectMode::kError;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;
    request->headers.SetHeader("Accept", "application/json");
    request->headers.SetHeader("DPoP", *proof);
    request->headers.SetHeader("Authorization", "DPoP " + token_);
    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                              kReputationTraffic);
    loader_->AttachStringForUpload(std::move(*body), "application/json");
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&ReputationLookup::OnResponse, weak_.GetWeakPtr()),
        1024);
  }

  void OnResponse(std::optional<std::string> body) {
    using Classification = ActivationService::DomainReputation::Classification;
    constexpr auto kClassifications =
        base::MakeFixedFlatMap<std::string_view, Classification>({
            {"favorable", Classification::kFavorable},
            {"caution", Classification::kCaution},
            {"suspect", Classification::kSuspect},
            {"dangerous", Classification::kDangerous},
            {"unknown", Classification::kUnknown},
        });

    std::optional<ActivationService::DomainReputation> result;
    const auto* info = loader_->ResponseInfo();
    if (body && info && info->headers && info->headers->response_code() == 200) {
      const auto json = base::JSONReader::ReadDict(*body, base::JSON_PARSE_RFC);
      if (json) {
        const auto* host = json->FindString("host");
        const auto score = json->FindInt("score");
        const auto* classification = json->FindString("classification");
        const auto has_signals = json->FindBool("has_signals");
        const auto entry = classification ? kClassifications.find(*classification)
                                          : kClassifications.end();
        if (host && *host == host_ && score && *score >= 0 && *score <= 100 &&
            has_signals && entry != kClassifications.end() &&
            (*has_signals || entry->second == Classification::kUnknown)) {
          result.emplace(*score, entry->second, *has_signals);
        }
      }
    }
    Finish(result);
  }

  void Finish(std::optional<ActivationService::DomainReputation> result) {
    deadline_.Stop();
    weak_.InvalidateWeakPtrs();
    loader_.reset();
    std::move(reply_).Run(result);
  }

  const scoped_refptr<network::SharedURLLoaderFactory> factory_;
  const GURL endpoint_;
  const std::string host_;
  const std::string token_;
  base::OnceCallback<bool()> token_current_;
  ActivationService::ReputationReply reply_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  base::OneShotTimer deadline_;
  base::WeakPtrFactory<ReputationLookup> weak_{this};
};

std::unique_ptr<ActivationService>& Instance() {
  static base::NoDestructor<std::unique_ptr<ActivationService>> service;
  return *service;
}

std::string Read(const base::DictValue& value, std::string_view key) {
  const std::string* field = value.FindString(key);
  return field ? *field : std::string();
}

std::string_view ErrorCode(const base::DictValue& value) {
  const auto* error = value.FindDict("error");
  const auto* code = error ? error->FindString("code") : nullptr;
  return code ? std::string_view(*code) : std::string_view();
}

bool Digits(std::string_view text) {
  return std::ranges::all_of(text,
                             [](char c) { return base::IsAsciiDigit(c); });
}

bool SidebarId(std::string_view id) {
  return !id.empty() && id.size() <= 64 && id.front() != '-' &&
         std::ranges::all_of(id, [](char c) {
           return base::IsAsciiLower(c) || base::IsAsciiDigit(c) || c == '-';
         });
}

bool SidebarEntries(const base::ListValue* entries, bool services) {
  if (!entries || entries->size() > 200) {
    return false;
  }
  std::set<std::string> ids;
  for (const auto& value : *entries) {
    const auto* entry = value.GetIfDict();
    if (!entry || entry->size() != (services ? 3u : 4u)) {
      return false;
    }
    const auto id = Read(*entry, "id");
    const auto name = Read(*entry, "name");
    const auto category = Read(*entry, "category");
    const auto target = Read(*entry, "url");
    const GURL url(target);
    const bool home = services && id == "home";
    if (!SidebarId(id) || !ids.insert(id).second || name.empty() ||
        name.size() > 400 || (!services && (category.empty() || category.size() > 320)) ||
        target.size() > 512 ||
        (home ? target != "ph://ph-home/"
              : !url.is_valid() || !url.SchemeIs(url::kHttpsScheme) ||
                    !url.has_host() || url.has_username() || url.has_password())) {
      return false;
    }
  }
  return true;
}

bool ValidSidebar(const base::DictValue& sidebar) {
  const auto pharmacy = Read(sidebar, "pharmacy_id");
  return sidebar.size() == 3 && !pharmacy.empty() && pharmacy.size() <= 20 &&
         Digits(pharmacy) && SidebarEntries(sidebar.FindList("services"), true) &&
         SidebarEntries(sidebar.FindList("apps"), false);
}

bool Opaque(std::string_view text) {
  return text.size() == 43 && std::ranges::all_of(text, [](char c) {
           return base::IsAsciiAlphaNumeric(c) || c == '_' || c == '-';
         });
}

bool ValidId(std::string_view value) {
  return base::Uuid::ParseLowercase(value).is_valid();
}

bool ValidOrigin(const GURL& origin, bool demo) {
  if (demo) {
    return origin == GURL(kDemoOrigin);
  }
  return origin.SchemeIs(url::kHttpsScheme) && !origin.host().empty() &&
         origin.path() == "/" && !origin.has_query() && !origin.has_ref() &&
         !origin.has_username() && !origin.has_password();
}

std::string NewId() {
  return base::Uuid::GenerateRandomV4().AsLowercaseString();
}

std::optional<base::Time> ReadTime(const base::DictValue& value,
                                   std::string_view key) {
  const auto* string = value.FindString(key);
  base::Time parsed;
  if (!string || string->size() > 35 ||
      !base::Time::FromUTCString(string->c_str(), &parsed)) {
    return std::nullopt;
  }
  return parsed;
}

base::TimeDelta SecondsUntil(base::Time time) {
  return std::max(time - base::Time::Now(), base::TimeDelta());
}

std::optional<Configuration> ReadConfiguration(base::FilePath path,
                                                std::string root,
                                                std::string id) {
  std::string body;
  if (!base::ReadFileToStringWithMaxSize(path, &body,
                                        kMaxConfigurationResponseSize)) {
    return std::nullopt;
  }
  auto envelope = base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC, 16);
  return envelope ? VerifyConfiguration(*envelope, root, id) : std::nullopt;
}

}  // namespace

ActivationService::ActivationService(
    PrefService* prefs, scoped_refptr<network::SharedURLLoaderFactory> factory,
    base::RepeatingClosure on_revoked, KeyGenerator generate_key,
    ProofSigner sign_proof, std::optional<std::string> configuration_root,
    base::FilePath configuration_path, bool demo)
    : prefs_(prefs),
      factory_(std::move(factory)),
      key_tasks_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE})),
      on_revoked_(std::move(on_revoked)),
      generate_key_(std::move(generate_key)),
      sign_proof_(sign_proof ? std::move(sign_proof)
                             : base::BindRepeating(&SignProof)),
      demo_(demo),
      origin_(demo ? kDemoOrigin : BUILDFLAG(PH_ACTIVATION_SERVER_ORIGIN)),
      configuration_root_(configuration_root.value_or(
          BUILDFLAG(PH_CONFIGURATION_ROOT_PUBLIC_KEY))),
      configuration_path_(std::move(configuration_path)),
      configuration_tasks_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      backoff_(&kBackoff),
      configuration_backoff_(&kBackoff) {
  const auto& pref = prefs_->GetDict(demo_ ? kDemoPref : kPref);
  id_ = Read(pref, "id");
  key_label_ = Read(pref, "key_label");
  int status = pref.FindInt("status").value_or(0);
  if (status >= 0 && status <= static_cast<int>(Identity::kRevoked)) {
    identity_ = static_cast<Identity>(status);
  }
  switch (identity_) {
    case Identity::kPending:
      screen_ = Screen::kPreparing;
      ScheduleRefresh(base::Seconds(0));
      break;
    case Identity::kActivated:
      screen_ = Screen::kReady;
      if (const auto& sidebar_pref =
              prefs_->GetDict(demo_ ? kDemoSidebarPref : kSidebarPref);
          Read(sidebar_pref, "installation") == id_) {
        const auto* cached = sidebar_pref.FindDict("data");
        if (cached && ValidSidebar(*cached)) {
          sidebar_ = cached->Clone();
        }
      }
      if (!configuration_root_.empty() && !configuration_path_.empty()) {
        configuration_cache_loaded_ = false;
        configuration_tasks_->PostTaskAndReplyWithResult(
            FROM_HERE,
            base::BindOnce(&ReadConfiguration, configuration_path_,
                           configuration_root_, id_),
            base::BindOnce(&ActivationService::ConfigurationLoaded,
                           weak_.GetWeakPtr()));
      }
      ScheduleRefresh(base::Seconds(0));
      break;
    case Identity::kRevoked:
      screen_ = Screen::kRevoked;
      break;
    case Identity::kDraft:
      break;
  }
}

ActivationService::~ActivationService() = default;

void ActivationService::RegisterPrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kPref);
  registry->RegisterDictionaryPref(kDemoPref);
  registry->RegisterDictionaryPref(kSidebarPref);
  registry->RegisterDictionaryPref(kDemoSidebarPref);
}

ActivationService* ActivationService::Get() { return Instance().get(); }

void ActivationService::Initialize(
    PrefService* prefs, scoped_refptr<network::SharedURLLoaderFactory> factory,
    base::RepeatingClosure on_revoked, base::FilePath configuration_path) {
  const auto* command = base::CommandLine::ForCurrentProcess();
  const auto data_dir = command->GetSwitchValuePath("user-data-dir");
  auto root = command->GetSwitchValueASCII("ph-activation-demo");
  auto raw_root = base::Base64UrlDecode(
      root, base::Base64UrlDecodePolicy::DISALLOW_PADDING);
  const auto profile = data_dir.BaseName().MaybeAsASCII();
  const bool demo = raw_root && raw_root->size() == 32 &&
                    data_dir.IsAbsolute() &&
                    data_dir == configuration_path.DirName() &&
                    (profile == "demo-a-team" || profile == "demo-a-holder" ||
                     profile == "demo-b-team" || profile == "demo-b-holder");
  if (demo) {
    Instance() = std::make_unique<ActivationService>(
        prefs, std::move(factory), std::move(on_revoked),
        base::BindRepeating(&GenerateDemoKey),
        base::BindRepeating(&SignDemoProof), std::move(root),
        data_dir.AppendASCII("ph-demo-configuration.json"), true);
    return;
  }
  Instance() = std::make_unique<ActivationService>(
      prefs, std::move(factory), std::move(on_revoked), KeyGenerator(),
      ProofSigner(), std::nullopt, std::move(configuration_path));
}

void ActivationService::Shutdown() { Instance().reset(); }

bool ActivationService::ShouldShowOnStartup() const {
  return identity_ != Identity::kActivated;
}

bool ActivationService::CanOpenSpace() const {
  return screen_ == Screen::kReady;
}

base::ScopedClosureRunner ActivationService::LookupDomainReputation(
    std::string host,
    ReputationReply reply) {
  if (identity_ != Identity::kActivated || token_.empty() ||
      base::TimeTicks::Now() >= token_expires_ || !factory_ ||
      demo_ || !ValidOrigin(origin_, demo_)) {
    return {};
  }
  if (host.ends_with('.')) {
    host.pop_back();
  }
  const GURL candidate("https://" + host + "/");
  if (!candidate.is_valid() || candidate.host() != host ||
      candidate.HostIsIPAddress() || net::IsHostnameNonUnique(host)) {
    return {};
  }

  const GURL endpoint = origin_.Resolve(kDomainReputationPath);
  auto token_current = base::BindOnce(
      [](base::WeakPtr<ActivationService> service, const std::string& token) {
        return service && service->identity_ == Identity::kActivated &&
               service->token_ == token &&
               base::TimeTicks::Now() < service->token_expires_;
      },
      weak_.GetWeakPtr(), token_);
  auto lookup = std::make_unique<ReputationLookup>(
      factory_, endpoint, std::move(host), token_, std::move(token_current),
      std::move(reply));
  auto sign = base::BindOnce(sign_proof_, id_, key_label_, "POST",
                             endpoint.spec(), std::string(), token_);
  lookup->Start(*key_tasks_, std::move(sign));
  return base::ScopedClosureRunner(base::BindOnce(
      [](std::unique_ptr<ReputationLookup>) {}, std::move(lookup)));
}

base::DictValue ActivationService::GetState() const {
  constexpr auto kScreens = std::to_array<std::string_view>(
      {"activation", "otp", "preparing", "ready", "revoked"});
  return base::DictValue()
      .Set("screen", kScreens[static_cast<size_t>(screen_)])
      .Set("demo", demo_)
      .Set("busy", busy_)
      .Set("error", error_)
      .Set("suffix", suffix_)
      .Set("resendSeconds",
           static_cast<int>(std::min(SecondsUntil(resend_after_)
                                         .CeilToMultiple(base::Seconds(1))
                                         .InSeconds(),
                                     int64_t{86400})))
      .Set("registered", identity_ == Identity::kActivated)
      .Set("pharmacy", pharmacy_)
      .Set("groups", groups_.Clone())
      .Set("configured", configuration_ && configuration_->expires > base::Time::Now());
}

base::DictValue ActivationService::GetHomeState() const {
  if (identity_ != Identity::kActivated) {
    return base::DictValue().Set("status", "inactive");
  }
  if (!configuration_) {
    return base::DictValue().Set("status", "unavailable");
  }
  const auto now = base::Time::Now();
  if (configuration_->expires <= now ||
      configuration_->issued > now + base::Minutes(2)) {
    return base::DictValue().Set("status", "expired");
  }
  return configuration_->home.Clone().Set("status", "ready");
}

bool ActivationService::HasSidebar() const {
  return identity_ == Identity::kActivated;
}

bool ActivationService::IsSidebarEndpoint(Endpoint endpoint) {
  return endpoint == Endpoint::kSidebar ||
         endpoint == Endpoint::kAppCatalog ||
         endpoint == Endpoint::kUpdateSidebar;
}

void ActivationService::SyncSidebar() {
  if (base::TimeTicks::Now() >= next_sidebar_sync_) {
    SidebarRequest(Endpoint::kSidebar, {}, {});
  }
}

void ActivationService::FetchAppCatalog(SidebarReply reply) {
  SidebarRequest(Endpoint::kAppCatalog, {}, std::move(reply));
}

void ActivationService::UpdateSidebarApp(std::string app_id,
                                         bool add,
                                         SidebarReply reply) {
  if (!SidebarId(app_id)) {
    std::move(reply).Run(std::nullopt);
    return;
  }
  SidebarRequest(Endpoint::kUpdateSidebar,
                 base::DictValue().Set("app_id", app_id)
                     .Set("action", add ? "add" : "remove"),
                 std::move(reply));
}

void ActivationService::SidebarRequest(Endpoint endpoint,
                                       base::DictValue body,
                                       SidebarReply reply) {
  if (!HasSidebar() || !sidebar_supported_ || token_.empty() ||
      base::TimeTicks::Now() >= token_expires_) {
    if (reply) {
      std::move(reply).Run(std::nullopt);
    }
    return;
  }
  if (sidebar_pending_) {
    if (reply) {
      sidebar_queue_.push_back(base::BindOnce(
          &ActivationService::SidebarRequest, sidebar_weak_.GetWeakPtr(),
          endpoint, std::move(body), std::move(reply)));
    }
    return;
  }
  sidebar_pending_ = true;
  Request(endpoint, std::move(body), {},
          base::BindOnce(&ActivationService::OnSidebarResponse,
                         weak_.GetWeakPtr(), endpoint, std::move(reply)));
}

void ActivationService::OnSidebarResponse(Endpoint endpoint,
                                          SidebarReply reply,
                                          Response response) {
  sidebar_pending_ = false;
  if (HasSidebar() && response.status == 403 &&
      ErrorCode(response.json) == "device_revoked") {
    // Let the activation channel handle revocation once its request finishes.
    ScheduleRefresh(base::Seconds(0));
  }
  bool valid = HasSidebar() && response.status == 200;
  if (endpoint == Endpoint::kAppCatalog) {
    valid = valid && SidebarEntries(response.json.FindList("apps"), false);
  } else {
    valid = valid && ValidSidebar(response.json) &&
            Read(response.json, "pharmacy_id") == sidebar_pharmacy_;
    if (valid) {
      next_sidebar_sync_ = base::TimeTicks::Now() + base::Minutes(5);
      if (sidebar_ != response.json) {
        sidebar_ = response.json.Clone();
        prefs_->SetDict(demo_ ? kDemoSidebarPref : kSidebarPref,
                        base::DictValue().Set("installation", id_)
                            .Set("data", sidebar_.Clone()));
        prefs_->CommitPendingWrite();
        changes_.Notify();
      }
    }
  }
  if (reply) {
    std::move(reply).Run(valid ? std::make_optional(std::move(response.json))
                              : std::nullopt);
  }
  while (!sidebar_pending_ && !sidebar_queue_.empty()) {
    auto next = std::move(sidebar_queue_.front());
    sidebar_queue_.pop_front();
    std::move(next).Run();
  }
}

void ActivationService::ClearSidebar() {
  sidebar_weak_.InvalidateWeakPtrs();
  sidebar_.clear();
  sidebar_loader_.reset();
  sidebar_pending_ = false;
  sidebar_queue_.clear();
  sidebar_supported_ = false;
  sidebar_pharmacy_.clear();
  next_sidebar_sync_ = {};
  prefs_->ClearPref(demo_ ? kDemoSidebarPref : kSidebarPref);
}

base::CallbackListSubscription ActivationService::Observe(
    base::RepeatingClosure callback) {
  return changes_.Add(std::move(callback));
}

void ActivationService::Save(Identity identity, base::OnceClosure done) {
  identity_ = identity;
  prefs_->SetDict(demo_ ? kDemoPref : kPref, base::DictValue()
                             .Set("id", id_)
                             .Set("key_label", key_label_)
                             .Set("status", static_cast<int>(identity)));
  prefs_->CommitPendingWrite(std::move(done));
}

void ActivationService::Finish(std::string error) {
  busy_ = false;
  error_ = std::move(error);
  changes_.Notify();
}

void ActivationService::Begin(std::string code) {
  if (busy_ || screen_ != Screen::kActivation) {
    return;
  }
  if (code.size() != 10 || code[4] != '-' || code[7] != '-' ||
      !Digits(std::string_view(code).substr(0, 4)) ||
      !Digits(std::string_view(code).substr(8, 2)) ||
      !base::IsAsciiAlpha(code[5]) || !base::IsAsciiAlpha(code[6])) {
    Finish("invalid_code");
    return;
  }
  if (!resend_after_.is_null() && base::Time::Now() < resend_after_) {
    Finish("rate_limited");
    return;
  }
  if (!generate_key_ &&
      std::string_view(BUILDFLAG(PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP)).empty()) {
    Finish("keychain_not_configured");
    return;
  }
  busy_ = true;
  error_.clear();
  changes_.Notify();
  code = base::ToUpperASCII(code);
  if (!key_label_.empty()) {
    SendStart(std::move(code));
    return;
  }
  id_ = NewId();
  key_tasks_->PostTaskAndReplyWithResult(
      FROM_HERE, generate_key_ ? base::BindOnce(generate_key_, id_)
                               : base::BindOnce(&GenerateKey, id_),
      base::BindOnce(&ActivationService::KeyGenerated, weak_.GetWeakPtr(),
                     std::move(code)));
}

void ActivationService::KeyGenerated(std::string code,
                                     std::optional<std::string> label) {
  if (!label) {
    Finish("key_unavailable");
    return;
  }
  key_label_ = std::move(*label);
  Save(Identity::kDraft, base::BindOnce(&ActivationService::SendStart,
                                        weak_.GetWeakPtr(), std::move(code)));
}

void ActivationService::SendStart(std::string code) {
  const auto digest = crypto::SHA256HashString(code);
  if (start_digest_ != digest || start_request_.empty()) {
    start_digest_ = digest;
    start_request_ = NewId();
  }
  Request(Endpoint::kStart,
          base::DictValue()
              .Set("code", std::move(code))
              .Set("installation_id", id_)
              .Set("request_id", start_request_),
          {},
          base::BindOnce(
              [](base::WeakPtr<ActivationService> self, Response response) {
                if (self) self->OnSms(std::move(response), false);
              },
              weak_.GetWeakPtr()));
}

void ActivationService::Resend() {
  if (busy_ || screen_ != Screen::kOtp) {
    return;
  }
  if (base::Time::Now() >= session_expires_) {
    ClearSession();
    screen_ = Screen::kActivation;
    Finish("session_expired");
    return;
  }
  if (base::Time::Now() < resend_after_) {
    Finish("rate_limited");
    return;
  }
  busy_ = true;
  error_.clear();
  changes_.Notify();
  if (resend_request_.empty()) {
    resend_request_ = NewId();
  }
  Request(Endpoint::kResend,
          base::DictValue()
              .Set("session_id", session_)
              .Set("request_id", resend_request_),
          session_nonce_,
          base::BindOnce(
              [](base::WeakPtr<ActivationService> self, Response response) {
                if (self) self->OnSms(std::move(response), true);
              },
              weak_.GetWeakPtr()));
}

void ActivationService::OnSms(Response response, bool resend) {
  const bool unconfirmed =
      response.status == 503 && ErrorCode(response.json) == "sms_unconfirmed";
  if (response.status == 202 || unconfirmed) {
    std::string id = Read(response.json, "session_id");
    std::string suffix = Read(response.json, "masked_phone_suffix");
    const auto expires = ReadTime(response.json, "session_expires_at");
    const auto otp = ReadTime(response.json, "otp_expires_at");
    const auto after = ReadTime(response.json, "resend_after");
    if (!ValidId(id) || (resend && id != session_) || !Opaque(response.nonce) ||
        suffix.size() != 4 || !Digits(suffix) || !expires || !otp || !after ||
        *otp > *expires) {
      Finish("service_unavailable");
      return;
    }
    session_ = std::move(id);
    session_nonce_ = std::move(response.nonce);
    suffix_ = std::move(suffix);
    session_expires_ = *expires;
    otp_expires_ = *otp;
    resend_after_ = std::max(*after, base::Time::Now() + response.retry_after);
    resend_request_.clear();
    screen_ = Screen::kOtp;
    Finish(unconfirmed ? "sms_unconfirmed" : "");
    return;
  }
  if (response.status == 429) {
    resend_after_ =
        base::Time::Now() + std::max(response.retry_after, base::Seconds(1));
    Finish("rate_limited");
  } else if (response.status == 401 &&
             ErrorCode(response.json) == "activation_invalid") {
    ClearSession();
    screen_ = Screen::kActivation;
    Finish(resend ? "session_expired" : "invalid_code");
  } else if (response.status == -1) {
    Finish("key_unavailable");
  } else {
    Finish(response.status == 0 ? "connection" : "service_unavailable");
  }
}

void ActivationService::Verify(std::string otp) {
  if (busy_ || screen_ != Screen::kOtp) {
    return;
  }
  if (base::Time::Now() >= session_expires_) {
    ClearSession();
    screen_ = Screen::kActivation;
    Finish("session_expired");
    return;
  }
  if (otp.size() != 6 || !Digits(otp) || base::Time::Now() >= otp_expires_) {
    Finish(base::Time::Now() >= otp_expires_ ? "otp_expired" : "invalid_otp");
    return;
  }
  busy_ = true;
  error_.clear();
  changes_.Notify();
  Save(Identity::kPending, base::BindOnce(&ActivationService::SendVerification,
                                          weak_.GetWeakPtr(), std::move(otp)));
}

void ActivationService::SendVerification(std::string otp) {
  Request(
      Endpoint::kVerify,
      base::DictValue().Set("session_id", session_).Set("otp", std::move(otp)),
      session_nonce_,
      base::BindOnce(&ActivationService::OnVerified, weak_.GetWeakPtr()));
}

void ActivationService::OnVerified(Response response) {
  if (response.status == 201 && Read(response.json, "installation_id") == id_ &&
      response.json.FindInt("key_generation").value_or(0) > 0) {
    Save(Identity::kActivated);
    ClearSession();
    screen_ = Screen::kPreparing;
    changes_.Notify();
    Authenticate();
    return;
  }
  if (response.status == 401 &&
      ErrorCode(response.json) == "activation_invalid") {
    Save(Identity::kDraft);
    if (++attempts_ >= 5) {
      ClearSession();
      screen_ = Screen::kActivation;
      Finish("session_expired");
    } else {
      Finish("invalid_otp");
    }
    return;
  }
  if (response.status == 429 || response.status == -1) {
    Save(Identity::kDraft);
    Finish(response.status == 429 ? "rate_limited" : "key_unavailable");
    return;
  }
  recovery_from_verify_ = true;
  screen_ = Screen::kPreparing;
  changes_.Notify();
  Authenticate();
}

void ActivationService::Retry() {
  if (!busy_ && (screen_ == Screen::kPreparing || screen_ == Screen::kReady)) {
    Refresh();
  }
}

void ActivationService::Reset() {
  if (busy_ || (screen_ != Screen::kRevoked && error_ != "key_unavailable")) {
    return;
  }
  refresh_timer_.Stop();
  backoff_.Reset();
  if (!demo_ && !id_.empty() && !key_label_.empty()) {
    key_tasks_->PostTask(FROM_HERE,
                         base::BindOnce(&DeleteKey, id_, key_label_));
  }
  id_.clear();
  key_label_.clear();
  token_.clear();
  pharmacy_.clear();
  groups_.clear();
  ClearSession();
  ClearConfiguration();
  ClearSidebar();
  Save(Identity::kDraft);
  screen_ = Screen::kActivation;
  Finish();
}

void ActivationService::ClearSession() {
  session_.clear();
  session_nonce_.clear();
  suffix_.clear();
  start_digest_.clear();
  start_request_.clear();
  resend_request_.clear();
  session_expires_ = base::Time();
  otp_expires_ = base::Time();
  resend_after_ = base::Time();
  attempts_ = 0;
  recovery_from_verify_ = false;
}

void ActivationService::ScheduleRefresh(base::TimeDelta delay) {
  refresh_timer_.Start(
      FROM_HERE, delay,
      base::BindOnce(&ActivationService::Refresh, weak_.GetWeakPtr()));
}

void ActivationService::Refresh() {
  if (identity_ != Identity::kPending && identity_ != Identity::kActivated) {
    return;
  }
  if (busy_) {
    ScheduleRefresh(base::Seconds(5));
    return;
  }
  if (backoff_.ShouldRejectRequest()) {
    ScheduleRefresh(backoff_.GetTimeUntilRelease());
    return;
  }
  busy_ = true;
  if (screen_ == Screen::kPreparing) {
    error_.clear();
    changes_.Notify();
  }
  if (token_.empty() || base::TimeTicks::Now() >= token_expires_) {
    Authenticate();
  } else {
    GetIdentity();
  }
}

void ActivationService::Authenticate() {
  token_.clear();
  if (!ValidId(id_) || key_label_.empty()) {
    Response response;
    response.status = -1;
    RefreshFailed(std::move(response));
    return;
  }
  Request(Endpoint::kChallenge,
          base::DictValue().Set("installation_id", id_).Set("purpose", "token"),
          {},
          base::BindOnce(&ActivationService::OnChallenge, weak_.GetWeakPtr()));
}

void ActivationService::OnChallenge(Response response) {
  std::string challenge = Read(response.json, "challenge_id");
  if (response.status != 200 || !ValidId(challenge) ||
      !Opaque(response.nonce)) {
    RefreshFailed(std::move(response));
    return;
  }
  Request(Endpoint::kToken,
          base::DictValue()
              .Set("installation_id", id_)
              .Set("challenge_id", challenge),
          std::move(response.nonce),
          base::BindOnce(&ActivationService::OnToken, weak_.GetWeakPtr()));
}

void ActivationService::OnToken(Response response) {
  if (HandleRevocation(response)) {
    return;
  }
  if (response.status == 401 && identity_ == Identity::kPending &&
      ErrorCode(response.json) == "invalid_dpop_proof") {
    Save(Identity::kDraft);
    if (recovery_from_verify_ && base::Time::Now() < session_expires_) {
      screen_ = Screen::kOtp;
      recovery_from_verify_ = false;
      Finish("connection");
    } else {
      ClearSession();
      screen_ = Screen::kActivation;
      Finish("session_expired");
    }
    return;
  }
  const int seconds = response.json.FindInt("expires_in").value_or(0);
  std::string token = Read(response.json, "access_token");
  if (response.status != 200 || !Opaque(token) || seconds < 1 ||
      seconds > 300 || Read(response.json, "token_type") != "DPoP") {
    RefreshFailed(std::move(response));
    return;
  }
  token_ = std::move(token);
  token_expires_ =
      base::TimeTicks::Now() + base::Seconds(std::max(1, seconds - 10));
  if (identity_ == Identity::kPending) {
    Save(Identity::kActivated);
    ClearSession();
    changes_.Notify();
  }
  GetIdentity();
}

void ActivationService::GetIdentity() {
  Request(Endpoint::kMe, {}, {},
          base::BindOnce(&ActivationService::OnIdentity, weak_.GetWeakPtr()));
}

void ActivationService::OnIdentity(Response response) {
  if (HandleRevocation(response)) {
    return;
  }
  const auto* pharmacy = response.json.FindDict("pharmacy");
  const auto* name = pharmacy ? pharmacy->FindString("name") : nullptr;
  const auto* groups = response.json.FindList("groups");
  if (response.status != 200 || Read(response.json, "installation_id") != id_ ||
      !name || name->empty() || name->size() > 512 || !groups) {
    RefreshFailed(std::move(response));
    return;
  }
  pharmacy_ = *name;
  const auto pharmacy_id = pharmacy->FindInt("id");
  if (pharmacy_id && !sidebar_.empty() &&
      Read(sidebar_, "pharmacy_id") != base::NumberToString(*pharmacy_id)) {
    ClearSidebar();
  }
  const auto* capabilities = response.json.FindList("capabilities");
  sidebar_supported_ = pharmacy_id && capabilities &&
      std::ranges::any_of(*capabilities, [](const auto& value) {
        return value.is_string() && value.GetString() == "sidebar:read";
      });
  if (sidebar_supported_) {
    sidebar_pharmacy_ = base::NumberToString(*pharmacy_id);
  }
  groups_.clear();
  for (const auto& group : *groups) {
    const auto* dict = group.GetIfDict();
    const auto* label = dict ? dict->FindString("name") : nullptr;
    if (label && !label->empty() && label->size() <= 512 &&
        groups_.size() < 30) {
      groups_.Append(*label);
    }
  }
  screen_ = Screen::kReady;
  error_.clear();
  changes_.Notify();
  SendHeartbeat();
}

void ActivationService::SendHeartbeat() {
#if defined(ARCH_CPU_ARM64)
  constexpr char architecture[] = "arm64";
#elif defined(ARCH_CPU_X86_64)
  constexpr char architecture[] = "x64";
#else
  constexpr char architecture[] = "other";
#endif
  Request(Endpoint::kHeartbeat,
          base::DictValue()
              .Set("os", "macos")
              .Set("architecture", architecture)
              .Set("channel", "stable")
              .Set("ghostery", "unknown")
              .Set("versions",
                   base::DictValue()
                       .Set("browser", version_info::GetHeliumVersionNumber())
                       .Set("chromium", version_info::GetVersionNumber())),
          {},
          base::BindOnce(&ActivationService::OnHeartbeat, weak_.GetWeakPtr()));
}

void ActivationService::OnHeartbeat(Response response) {
  if (HandleRevocation(response)) {
    return;
  }
  if (response.status == 204) {
    backoff_.Reset();
    ScheduleRefresh(base::Seconds(60) +
                    base::Seconds(base::RandIntInclusive(-10, 10)));
    SyncSidebar();
    if (configuration_cache_loaded_ && !configuration_path_.empty() &&
        !configuration_root_.empty() &&
        base::TimeTicks::Now() >= next_configuration_sync_) {
      FetchConfiguration();
    } else {
      Finish();
    }
  } else {
    RefreshFailed(std::move(response));
  }
}

void ActivationService::FetchConfiguration() {
  Request(Endpoint::kConfiguration, {}, {},
          base::BindOnce(&ActivationService::OnConfiguration, weak_.GetWeakPtr()));
}

void ActivationService::OnConfiguration(Response response) {
  if (HandleRevocation(response)) {
    return;
  }
  const auto now = base::Time::Now();
  if (response.status == 304 && configuration_ && configuration_->expires > now &&
      configuration_->issued <= now + base::Minutes(2)) {
    ConfigurationCommitted();
    return;
  }
  if (response.status != 200) {
    if (response.status == 401) {
      token_.clear();
    }
    FinishConfigurationSync(false, response.retry_after);
    return;
  }
  auto next = VerifyConfiguration(response.json, configuration_root_, id_);
  if (!next || next->expires <= now || next->issued > now + base::Minutes(2) ||
      (configuration_ &&
       (next->version < configuration_->version ||
        next->keyset_version < configuration_->keyset_version ||
        (next->keyset_version == configuration_->keyset_version &&
         next->manifest != configuration_->manifest) ||
        (next->version == configuration_->version &&
         next->etag != configuration_->etag)))) {
    FinishConfigurationSync(false);
    return;
  }
  if (configuration_ && next->etag == configuration_->etag) {
    ConfigurationCommitted();
    return;
  }
  auto serialized = base::WriteJson(response.json);
  if (!serialized || serialized->size() > kMaxConfigurationResponseSize) {
    FinishConfigurationSync(false);
    return;
  }
  configuration_tasks_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(
          [](base::FilePath path, std::string data) {
            return base::ImportantFileWriter::WriteFileAtomically(path, data);
          },
          configuration_path_, std::move(*serialized)),
      base::BindOnce(&ActivationService::ConfigurationWritten,
                     weak_.GetWeakPtr(), std::move(*next)));
}

void ActivationService::ConfigurationLoaded(std::optional<Configuration> cached) {
  configuration_cache_loaded_ = true;
  if (identity_ != Identity::kActivated || !cached) {
    return;
  }
  configuration_ = std::make_unique<Configuration>(std::move(*cached));
  ScheduleConfigurationExpiry();
  changes_.Notify();
}

void ActivationService::ConfigurationWritten(Configuration next, bool written) {
  if (!written) {
    FinishConfigurationSync(false);
    return;
  }
  configuration_ = std::make_unique<Configuration>(std::move(next));
  ScheduleConfigurationExpiry();
  ConfigurationCommitted();
}

void ActivationService::ConfigurationCommitted() {
  if (configuration_->version == acknowledged_configuration_) {
    FinishConfigurationSync(true);
    return;
  }
  changes_.Notify();
  Request(Endpoint::kAcknowledgeConfiguration,
          base::DictValue()
              .Set("version", configuration_->version)
              .Set("revision", configuration_->revision),
          {}, base::BindOnce(&ActivationService::OnConfigurationAcknowledged,
                             weak_.GetWeakPtr()));
}

void ActivationService::OnConfigurationAcknowledged(Response response) {
  if (HandleRevocation(response)) {
    return;
  }
  if (response.status == 204) {
    acknowledged_configuration_ = configuration_->version;
  } else if (response.status == 401) {
    token_.clear();
  }
  FinishConfigurationSync(response.status == 204, response.retry_after);
}

void ActivationService::FinishConfigurationSync(bool success,
                                                base::TimeDelta retry) {
  configuration_backoff_.InformOfRequest(success);
  const auto delay = success
                         ? base::Minutes(5) + base::Seconds(base::RandIntInclusive(-30, 30))
                         : std::max(configuration_backoff_.GetTimeUntilRelease(), retry);
  next_configuration_sync_ = base::TimeTicks::Now() + delay;
  Finish();
}

void ActivationService::ScheduleConfigurationExpiry() {
  configuration_expiry_.Stop();
  const auto delay = SecondsUntil(configuration_->expires);
  if (!delay.is_zero()) {
    configuration_expiry_.Start(
        FROM_HERE, delay,
        base::BindOnce([](ActivationService* service) { service->changes_.Notify(); },
                       base::Unretained(this)));
  }
}

void ActivationService::ClearConfiguration() {
  configuration_expiry_.Stop();
  configuration_.reset();
  configuration_backoff_.Reset();
  acknowledged_configuration_ = 0;
  next_configuration_sync_ = base::TimeTicks();
  if (!configuration_path_.empty()) {
    configuration_tasks_->PostTask(
        FROM_HERE, base::BindOnce(base::IgnoreResult(&base::DeleteFile),
                                  configuration_path_));
  }
}

void ActivationService::RefreshFailed(Response response) {
  if (response.status == 401) {
    token_.clear();
  }
  backoff_.InformOfRequest(false);
  ScheduleRefresh(
      std::max(backoff_.GetTimeUntilRelease(), response.retry_after));
  if (response.status == -1) {
    Finish("key_unavailable");
  } else if (screen_ == Screen::kPreparing || pharmacy_.empty()) {
    Finish(response.status == 0 ? "connection" : "service_unavailable");
  } else {
    Finish();
  }
}

bool ActivationService::HandleRevocation(const Response& response) {
  if (response.status != 403 || ErrorCode(response.json) != "device_revoked") {
    return false;
  }
  token_.clear();
  pharmacy_.clear();
  groups_.clear();
  ClearSession();
  ClearConfiguration();
  ClearSidebar();
  refresh_timer_.Stop();
  Save(Identity::kRevoked);
  screen_ = Screen::kRevoked;
  Finish();
  if (on_revoked_) {
    on_revoked_.Run();
  }
  return true;
}

std::string_view ActivationService::Path(Endpoint endpoint) {
  switch (endpoint) {
    case Endpoint::kStart:
      return "/api/v2/browser/enrollment/start";
    case Endpoint::kResend:
      return "/api/v2/browser/enrollment/resend";
    case Endpoint::kVerify:
      return "/api/v2/browser/enrollment/verify";
    case Endpoint::kChallenge:
      return "/api/v2/browser/devices/challenge";
    case Endpoint::kToken:
      return "/api/v2/browser/devices/token";
    case Endpoint::kMe:
      return "/api/v2/browser/devices/me";
    case Endpoint::kHeartbeat:
      return "/api/v2/browser/devices/heartbeat";
    case Endpoint::kConfiguration:
      return "/api/v2/browser/devices/configuration";
    case Endpoint::kAcknowledgeConfiguration:
      return "/api/v2/browser/devices/configuration/acknowledge";
    case Endpoint::kSidebar:
      return "/api/v2/browser/devices/sidebar";
    case Endpoint::kAppCatalog:
      return "/api/v2/browser/devices/app-catalog";
    case Endpoint::kUpdateSidebar:
      return "/api/v2/browser/devices/sidebar/apps";
  }
}

bool ActivationService::IsGet(Endpoint endpoint) {
  return endpoint == Endpoint::kMe || endpoint == Endpoint::kConfiguration ||
         endpoint == Endpoint::kSidebar || endpoint == Endpoint::kAppCatalog;
}

GURL ActivationService::EndpointUrl(Endpoint endpoint) const {
  const auto path = Path(endpoint);
  return demo_ ? origin_.Resolve(base::StrCat({"/api/demo", path.substr(4)}))
               : origin_.Resolve(path);
}

void ActivationService::Request(Endpoint endpoint, base::DictValue body,
                                std::string nonce, Reply reply) {
  if (!ValidOrigin(origin_, demo_) || !factory_) {
    std::move(reply).Run(Response());
    return;
  }
  std::string json;
  if (!IsGet(endpoint)) {
    auto serialized = base::WriteJson(body);
    if (!serialized) {
      std::move(reply).Run(Response());
      return;
    }
    json = std::move(*serialized);
  }
  if (endpoint == Endpoint::kChallenge) {
    Send(endpoint, std::move(json), {}, std::move(reply), std::string());
    return;
  }
  std::string method = IsGet(endpoint) ? "GET" : "POST";
  std::string target = EndpointUrl(endpoint).spec();
  std::string token =
      (IsGet(endpoint) || endpoint == Endpoint::kHeartbeat ||
       endpoint == Endpoint::kAcknowledgeConfiguration ||
       endpoint == Endpoint::kUpdateSidebar)
          ? token_
          : std::string();
  auto sign = base::BindOnce(sign_proof_, id_, key_label_, std::move(method),
                             std::move(target), std::move(nonce), token);
  key_tasks_->PostTaskAndReplyWithResult(
      FROM_HERE, std::move(sign),
      base::BindOnce(&ActivationService::Send,
                     IsSidebarEndpoint(endpoint) ? sidebar_weak_.GetWeakPtr()
                                                : weak_.GetWeakPtr(), endpoint,
                     std::move(json), std::move(token), std::move(reply)));
}

void ActivationService::Send(Endpoint endpoint, std::string body,
                             std::string token, Reply reply,
                             std::optional<std::string> proof) {
  const bool sidebar = IsSidebarEndpoint(endpoint);
  if (!proof || (sidebar && (token != token_ || !HasSidebar()))) {
    Response response;
    response.status = -1;
    std::move(reply).Run(std::move(response));
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = EndpointUrl(endpoint);
  request->method = IsGet(endpoint) ? "GET" : "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader("Accept", "application/json");
  if (endpoint == Endpoint::kConfiguration && configuration_ &&
      configuration_->expires > base::Time::Now()) {
    request->headers.SetHeader("If-None-Match", "\"" + configuration_->etag + "\"");
  }
  if (!proof->empty()) {
    request->headers.SetHeader("DPoP", *proof);
  }
  if (!token.empty()) {
    request->headers.SetHeader("Authorization", "DPoP " + token);
  }
  auto& loader = sidebar ? sidebar_loader_ : loader_;
  loader = network::SimpleURLLoader::Create(std::move(request), kTraffic);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(base::Seconds(12));
  if (!IsGet(endpoint)) {
    loader->AttachStringForUpload(std::move(body), "application/json");
  }
  loader->DownloadToString(
      factory_.get(),
      base::BindOnce(&ActivationService::RequestComplete, weak_.GetWeakPtr(),
                     endpoint, std::move(reply)),
      endpoint == Endpoint::kConfiguration ? kMaxConfigurationResponseSize
                                            : (sidebar ? 128 * 1024 : kMaxResponseSize));
}

void ActivationService::RequestComplete(Endpoint endpoint,
                                        Reply reply,
                                        std::optional<std::string> body) {
  Response response;
  auto& loader = IsSidebarEndpoint(endpoint) ? sidebar_loader_ : loader_;
  const auto* info = loader->ResponseInfo();
  if (info && info->headers) {
    response.status = info->headers->response_code();
    response.nonce =
        info->headers->GetNormalizedHeader("DPoP-Nonce").value_or("");
    int delay = 0;
    if (base::StringToInt(
            info->headers->GetNormalizedHeader("Retry-After").value_or(""),
            &delay)) {
      response.retry_after = base::Seconds(std::clamp(delay, 0, 86400));
    }
    if (body) {
      auto dict = base::JSONReader::ReadDict(*body, base::JSON_PARSE_RFC, 16);
      if (dict) {
        response.json = std::move(*dict);
      }
    }
  }
  loader.reset();
  std::move(reply).Run(std::move(response));
}

}  // namespace ph_activation
