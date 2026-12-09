// ph Browser customization.
#include "chrome/browser/ui/webui/ph_activation/activation_ui.h"

#include <algorithm>
#include <map>
#include <memory>
#include <utility>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "components/ph_activation/activation_service.h"
#include "components/ph_activation/grit/ph_activation_resources.h"
#include "components/search_engines/template_url_service.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "content/public/common/url_constants.h"
#include "net/base/isolation_info.h"
#include "net/base/load_flags.h"
#include "net/base/network_interfaces.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace ph_activation {
namespace {

constexpr auto kHomeTraffic = net::DefineNetworkTrafficAnnotation(
    "ph_published_home", R"(
      semantics {
        sender: "ph Browser professional home"
        description: "Loads the published pharmacy widgets and synchronizes the signed-in user's tasks and note."
        trigger: "Opening the professional home or modifying a personal widget."
        data: "Device authorization, the ph.fr session cookie, widget identifiers, and personal task or note changes."
        destination: WEBSITE
        internal { contacts { email: "contact@ph.fr" } }
        user_data { type: OTHER }
        last_reviewed: "2026-12-04"
      }
      policy {
        cookies_allowed: YES
        cookies_store: "user"
        setting: "Available in regular profiles on activated installations. Personal content requires an active ph.fr session."
        policy_exception_justification: "Specific to the ph Browser distribution."
      })");

class Handler : public content::WebUIMessageHandler {
 public:
  void RegisterMessages() override {
    web_ui()->RegisterMessageCallback(
        "phActivationState",
        base::BindRepeating(&Handler::State, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationBegin",
        base::BindRepeating(&Handler::Begin, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationResend",
        base::BindRepeating(&Handler::Resend, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationVerify",
        base::BindRepeating(&Handler::Verify, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationRetry",
        base::BindRepeating(&Handler::Retry, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationReset",
        base::BindRepeating(&Handler::Reset, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phActivationOpen",
        base::BindRepeating(&Handler::Open, base::Unretained(this)));
  }

 private:
  void OnJavascriptDisallowed() override { observation_ = {}; }

  void State(const base::ListValue& args) {
    if (!args.empty()) return;
    AllowJavascript();
    if (auto* service = ActivationService::Get()) {
      observation_ = service->Observe(
          base::BindRepeating(&Handler::Notify, base::Unretained(this)));
    }
    Notify();
  }

  void Notify() {
    if (auto* service = ActivationService::Get()) {
      FireWebUIListener("ph-activation-state", service->GetState());
    } else {
      FireWebUIListener("ph-activation-state",
                        base::DictValue()
                            .Set("screen", "activation")
                            .Set("error", "service_unavailable"));
    }
  }

  void Begin(const base::ListValue& args) {
    if (auto* service = ActivationService::Get();
        service && args.size() == 1 && args[0].is_string() &&
        args[0].GetString().size() <= 10) {
      service->Begin(args[0].GetString());
    }
  }

  void Resend(const base::ListValue& args) {
    if (auto* service = ActivationService::Get(); service && args.empty()) {
      service->Resend();
    }
  }

  void Verify(const base::ListValue& args) {
    if (auto* service = ActivationService::Get();
        service && args.size() == 1 && args[0].is_string() &&
        args[0].GetString().size() <= 6) {
      service->Verify(args[0].GetString());
    }
  }

  void Retry(const base::ListValue& args) {
    if (auto* service = ActivationService::Get(); service && args.empty()) {
      service->Retry();
    }
  }

  void Reset(const base::ListValue& args) {
    if (auto* service = ActivationService::Get(); service && args.empty()) {
      service->Reset();
    }
  }

  void Open(const base::ListValue& args) {
    if (auto* service = ActivationService::Get();
        service && args.empty() && service->CanOpenSpace()) {
      web_ui()->GetWebContents()->GetController().LoadURL(
          GURL(kHomeUrl), content::Referrer(),
          ui::PAGE_TRANSITION_LINK, "");
    }
  }

  base::CallbackListSubscription observation_;
};

class HomeHandler : public content::WebUIMessageHandler {
 public:
  void RegisterMessages() override {
    web_ui()->RegisterMessageCallback(
        "phHomeState",
        base::BindRepeating(&HomeHandler::State, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phHomeData",
        base::BindRepeating(&HomeHandler::Data, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phHomeRefresh",
        base::BindRepeating(&HomeHandler::Refresh, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phHomeSearch",
        base::BindRepeating(&HomeHandler::Search, base::Unretained(this)));
  }

 private:
  void OnJavascriptDisallowed() override {
    observation_ = {};
    weak_.InvalidateWeakPtrs();
    requests_.clear();
    csrf_.clear();
  }

  void State(const base::ListValue& args) {
    if (!args.empty()) {
      return;
    }
    AllowJavascript();
    if (auto* service = ActivationService::Get()) {
      observation_ = service->Observe(
          base::BindRepeating(&HomeHandler::Notify, base::Unretained(this)));
    }
    Notify();
  }

  void Notify() {
    auto* service = ActivationService::Get();
    if (!service) {
      FireWebUIListener("ph-home-state",
                        base::DictValue().Set("status", "unavailable"));
      return;
    }
    auto state = service->GetHomeState();
    state.Set("presentation_url", service->GetPresentationUrl().spec());
    if (service->HasSidebar()) {
      state.Set("workstation", net::GetHostName());
    }
    const GURL sign_in_url = service->GetHomeSignInUrl();
    if (sign_in_url.is_valid()) {
      state.Set("sign_in_url", sign_in_url.spec());
      GURL::Replacements profile, elevation;
      profile.SetPathStr("/accueil/profil");
      elevation.SetPathStr("/accueil/habilitation");
      state.Set("profile_url", sign_in_url.ReplaceComponents(profile).spec());
      state.Set("elevation_url", sign_in_url.ReplaceComponents(elevation).spec());
    }
    const int version = state.FindInt("version").value_or(0);
    if (version != version_) {
      csrf_.clear();
      version_ = version;
    }
    FireWebUIListener("ph-home-state", std::move(state));
  }

  void Refresh(const base::ListValue& args) {
    if (auto* service = ActivationService::Get(); service && args.empty()) {
      service->RefreshHomeConfiguration();
    }
  }

  void Search(const base::ListValue& args) {
    if (!IsJavascriptAllowed() || args.size() != 2 || !args[0].is_string() ||
        !args[1].is_string()) {
      return;
    }

    const auto& id = args[0].GetString();
    const std::string_view query =
        base::TrimWhitespaceASCII(args[1].GetString(), base::TRIM_ALL);
    auto* contents = web_ui()->GetWebContents();
    auto* search = TemplateURLServiceFactory::GetForProfile(
        Profile::FromBrowserContext(contents->GetBrowserContext()));
    GURL url;
    if (search && !query.empty() && query.size() <= 720) {
      url = search->GenerateSearchURLForDefaultSearchProvider(
          base::UTF8ToUTF16(query));
    }
    const bool can_open = url.SchemeIsHTTPOrHTTPS();
    ResolveJavascriptCallback(base::Value(id), base::Value(can_open));
    if (can_open) {
      contents->GetController().LoadURL(url, content::Referrer(),
                                       ui::PAGE_TRANSITION_GENERATED, "");
    }
  }

  void Data(const base::ListValue& args) {
    if (!IsJavascriptAllowed() || args.empty() || !args[0].is_string()) {
      return;
    }
    const auto& id = args[0].GetString();
    if (!id.starts_with("phHomeData_") || id.size() > 40 || requests_.contains(id)) {
      return;
    }
    if (args.size() != 4 || !args[1].is_string() || !args[2].is_string() ||
        !args[3].is_dict() || args[1].GetString().size() > 80 ||
        args[2].GetString().size() > 6) {
      Reply(id, 400);
      return;
    }
    const std::string& path = args[1].GetString();
    const std::string& method = args[2].GetString();
    auto encoded = base::WriteJson(args[3].GetDict());
    if (!encoded || encoded->size() > 25000 ||
        (method == "GET" && !args[3].GetDict().empty())) {
      Reply(id, 400);
      return;
    }
    auto* service = ActivationService::Get();
    if (!service || requests_.size() >= 12) {
      Reply(id, 503);
      return;
    }
    const bool acknowledgment = method == "POST" && path.starts_with("/annonces/");
    if (method != "GET" && !acknowledgment && csrf_.empty()) {
      Reply(id, 401);
      return;
    }
    requests_.emplace(id, nullptr);
    service->AuthorizeHomeRequest(
        method, path,
        base::BindOnce(&HomeHandler::Send, weak_.GetWeakPtr(), id, method,
                       std::move(*encoded), method == "GET" && path.empty(),
                       acknowledgment));
  }

  void Send(std::string id, std::string method, std::string body, bool session,
            bool acknowledgment,
            std::optional<ActivationService::HomeAuthorization> authorization) {
    if (!authorization) {
      requests_.erase(id);
      Reply(id, 503);
      return;
    }
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = authorization->url;
    request->method = method;
    request->credentials_mode = acknowledgment
        ? network::mojom::CredentialsMode::kOmit
        : network::mojom::CredentialsMode::kInclude;
    request->redirect_mode = network::mojom::RedirectMode::kError;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;
    const auto origin = url::Origin::Create(authorization->url);
    request->request_initiator = origin;
    request->trusted_params = network::ResourceRequest::TrustedParams();
    request->trusted_params->isolation_info = net::IsolationInfo::CreateForInternalRequest(origin);
    request->site_for_cookies = request->trusted_params->isolation_info.site_for_cookies();
    request->headers.SetHeader("Accept", "application/json");
    if (session) {
      request->headers.SetHeader(kNavigationHeader,
                                 ActivationService::BrowserRunId());
    }
    request->headers.SetHeader("DPoP", authorization->proof);
    request->headers.SetHeader("Authorization", "DPoP " + authorization->token);
    if (method != "GET" && !acknowledgment) {
      if (csrf_.empty()) {
        requests_.erase(id);
        Reply(id, 401);
        return;
      }
      request->headers.SetHeader("X-CSRF-TOKEN", csrf_);
    }

    auto loader = network::SimpleURLLoader::Create(std::move(request), kHomeTraffic);
    loader->SetAllowHttpErrorResults(true);
    loader->SetTimeoutDuration(base::Seconds(12));
    if (method != "GET") {
      loader->AttachStringForUpload(std::move(body), "application/json");
    }
    auto factory = web_ui()->GetWebContents()->GetBrowserContext()
        ->GetDefaultStoragePartition()->GetURLLoaderFactoryForBrowserProcess();
    auto* pending = loader.get();
    requests_.at(id) = std::move(loader);
    pending->DownloadToString(factory.get(), base::BindOnce(
        &HomeHandler::Result, weak_.GetWeakPtr(), std::move(id), session,
        std::move(*authorization)), 512 * 1024);
  }

  void Result(std::string id, bool session,
              ActivationService::HomeAuthorization authorization,
              std::optional<std::string> body) {
    auto entry = requests_.find(id);
    auto loader = std::move(entry->second);
    requests_.erase(entry);
    auto* service = ActivationService::Get();
    if (!service || !service->IsHomeAuthorizationCurrent(authorization)) {
      Reply(id, 403);
      return;
    }
    const auto* info = loader->ResponseInfo();
    const int status = info && info->headers ? info->headers->response_code() : 503;
    if (status == 401 || status == 403 || status == 419) {
      csrf_.clear();
    }
    if ((status != 200 && status != 409) || !body || !info ||
        info->mime_type != "application/json") {
      Reply(id, status == 200 ? 503 : status);
      return;
    }
    auto data = base::JSONReader::ReadDict(*body, base::JSON_PARSE_RFC, 16);
    if (!data) {
      Reply(id, 503);
      return;
    }
    if (session) {
      const auto* token = data->FindString("csrf");
      csrf_ = token && token->size() == 40 &&
                      std::ranges::all_of(*token, [](char c) { return base::IsAsciiAlphaNumeric(c); })
                  ? *token : std::string();
    }
    data->Remove("csrf");
    Reply(id, status, std::move(*data));
  }

  void Reply(const std::string& id, int status, base::DictValue data = {}) {
    ResolveJavascriptCallback(base::Value(id),
        base::Value(base::DictValue().Set("status", status).Set("data", std::move(data))));
  }

  base::CallbackListSubscription observation_;
  int version_ = 0;
  std::string csrf_;
  std::map<std::string, std::unique_ptr<network::SimpleURLLoader>> requests_;
  base::WeakPtrFactory<HomeHandler> weak_{this};
};

void RestrictSource(content::WebUIDataSource* source) {
  source->AddResourcePath("ph.svg", IDR_PH_ACTIVATION_LOGO);
  source->AddResourcePath("dm-sans.woff2", IDR_PH_ACTIVATION_DM_SANS);
  source->AddResourcePath("fraunces.woff2", IDR_PH_ACTIVATION_FRAUNCES);
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ConnectSrc, "connect-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FrameSrc, "frame-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FormAction, "form-action 'none';");
}

}  // namespace

ActivationUIConfig::ActivationUIConfig()
    : DefaultWebUIConfig(content::kChromeUIScheme, kHost) {}

bool ActivationUIConfig::IsWebUIEnabled(content::BrowserContext* context) {
  return Profile::FromBrowserContext(context)->IsRegularProfile();
}

ActivationUI::ActivationUI(content::WebUI* web_ui)
    : content::WebUIController(web_ui) {
  auto* source = content::WebUIDataSource::CreateAndAdd(
      web_ui->GetWebContents()->GetBrowserContext(), kHost);
  source->SetDefaultResource(IDR_PH_ACTIVATION_HTML);
  source->AddResourcePath("activation.css", IDR_PH_ACTIVATION_CSS);
  source->AddResourcePath("activation.js", IDR_PH_ACTIVATION_JS);
  RestrictSource(source);
  web_ui->AddMessageHandler(std::make_unique<Handler>());
}

ActivationUI::~ActivationUI() = default;

HomeUIConfig::HomeUIConfig()
    : DefaultWebUIConfig(content::kChromeUIScheme, kHomeHost) {}

bool HomeUIConfig::IsWebUIEnabled(content::BrowserContext* context) {
  return Profile::FromBrowserContext(context)->IsRegularProfile();
}

HomeUI::HomeUI(content::WebUI* web_ui) : content::WebUIController(web_ui) {
  auto* source = content::WebUIDataSource::CreateAndAdd(
      web_ui->GetWebContents()->GetBrowserContext(), kHomeHost);
  source->SetDefaultResource(IDR_PH_HOME_HTML);
  source->AddResourcePath("home.js", IDR_PH_HOME_JS);
  source->AddResourcePath("home.css", IDR_PH_HOME_CSS);
  source->AddResourcePath("public-sans.woff2", IDR_PH_HOME_PUBLIC_SANS);
  std::string images = "img-src 'self' data:";
  if (auto* service = ActivationService::Get(); service && service->GetHomeOrigin().is_valid()) {
    images += " " + service->GetHomeOrigin().Resolve("/images/").spec();
  }
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ImgSrc, images + ";");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FontSrc, "font-src 'self';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::TrustedTypes, "trusted-types vue;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::WorkerSrc, "worker-src 'none';");
  RestrictSource(source);
  web_ui->AddMessageHandler(std::make_unique<HomeHandler>());
}

HomeUI::~HomeUI() = default;

}  // namespace ph_activation
