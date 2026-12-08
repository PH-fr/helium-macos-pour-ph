// ph Browser customization.
#include "chrome/browser/ui/webui/ph_activation/cyber_demo_ui.h"

#include <memory>
#include <utility>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/raw_ref.h"
#include "base/strings/strcat.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "components/download/public/common/download_item.h"
#include "components/ph_activation/grit/ph_activation_resources.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "content/public/common/url_constants.h"
#include "extensions/browser/extension_registry.h"
#include "net/base/load_flags.h"
#include "net/base/url_util.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "url/gurl.h"

namespace ph_activation {
namespace {

constexpr char kLabSwitch[] = "ph-cyber-demo";
constexpr char kGhosteryId[] = "gachnfhfheonlkffccfmjgfcolgclbkf";
constexpr char kReceiptEndpoint[] = "http://127.0.0.1:8767/receipt?run=";

bool HasSwitch(std::string_view name) {
  return base::CommandLine::ForCurrentProcess()->HasSwitch(name);
}

bool IsLive() {
  return base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
             kLabSwitch) == "live";
}

const std::string *RunId(const base::ListValue &args, size_t index) {
  if (index >= args.size()) {
    return nullptr;
  }
  const auto *id = args[index].GetIfString();
  return id && base::Uuid::ParseLowercase(*id).is_valid() ? id : nullptr;
}

GURL ScenarioUrl(std::string_view action, std::string_view run) {
  if (IsLive()) {
    return action == "symbaloo" ? GURL("https://www.symbaloo.com/") : GURL();
  }
  if (action == "downloads") {
    return GURL("chrome://downloads/");
  }
  if (action == "http") {
    return GURL("http://http.ph-fixtures.test:8769/");
  }
  if (action == "manager" && HasSwitch("ph-cyber-demo-manager")) {
    return GURL("http://127.0.0.1:8766/navigateurs/installations");
  }
  if (action == "vault" && HasSwitch("ph-cyber-demo-vault")) {
    return GURL("https://login.ph-vault.test:8443/");
  }

  std::string host;
  std::string_view path;
  if (action == "portal" || action == "consent" || action == "gpc") {
    host = base::StrCat({"portal-", run, ".ph-fixtures.test"});
    path = action == "portal" ? "portail" : action;
  } else if (action == "dns-allowed" || action == "dns-blocked") {
    host = base::StrCat({action == "dns-allowed" ? "allowed-" : "blocked-", run,
                         ".ph-fixtures.test"});
    path = "dns";
  } else if (action == "risk-file" || action == "safe-file") {
    host = action == "risk-file" ? "documents.ph-risk-files.test"
                                 : "documents.ph-files.test";
    path = "download";
  } else {
    return GURL();
  }
  return GURL(base::StrCat({"https://", host, ":8768/", path, "?run=", run}));
}

class Handler : public content::WebUIMessageHandler {
public:
  explicit Handler(CyberDemoUI &controller) : controller_(controller) {}

  void RegisterMessages() override {
    web_ui()->RegisterMessageCallback(
        "phCyberContext",
        base::BindRepeating(&Handler::Context, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phCyberLaunch",
        base::BindRepeating(&Handler::Launch, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phCyberReceipt",
        base::BindRepeating(&Handler::Receipt, base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "phCyberClose",
        base::BindRepeating(&Handler::Close, base::Unretained(this)));
  }

private:
  Profile *profile() {
    return Profile::FromBrowserContext(
        web_ui()->GetWebContents()->GetBrowserContext());
  }

  void OnJavascriptDisallowed() override { loader_.reset(); }

  void Context(const base::ListValue &args) {
    if (!args.empty() || controller_->window().empty()) {
      return;
    }
    AllowJavascript();
    const auto *extensions = extensions::ExtensionRegistry::Get(profile());
    FireWebUIListener(
        "ph-cyber-context",
        base::DictValue()
            .Set("window", controller_->window())
            .Set("live", IsLive())
            .Set("ghostery",
                 extensions &&
                     extensions->enabled_extensions().Contains(kGhosteryId))
            .Set("manager", HasSwitch("ph-cyber-demo-manager"))
            .Set("vault", HasSwitch("ph-cyber-demo-vault")));
    if (auto embedder = controller_->embedder()) {
      embedder->ShowUI();
    }
  }

  void Launch(const base::ListValue &args) {
    if (!IsJavascriptAllowed() || args.size() != 2 || !args[0].is_string()) {
      return;
    }
    if (const auto *run = RunId(args, 1)) {
      controller_->Launch(ScenarioUrl(args[0].GetString(), *run));
    }
  }

  void Close(const base::ListValue &args) {
    if (args.empty()) {
      if (auto embedder = controller_->embedder()) {
        embedder->CloseUI();
      }
    }
  }

  void Receipt(const base::ListValue &args) {
    if (!IsJavascriptAllowed() || IsLive() || loader_ || args.size() != 1) {
      return;
    }

    const auto *run = RunId(args, 0);
    if (!run) {
      return;
    }
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(base::StrCat({kReceiptEndpoint, *run}));
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->redirect_mode = network::mojom::RedirectMode::kError;
    request->load_flags = net::LOAD_DISABLE_CACHE | net::LOAD_BYPASS_PROXY;
    constexpr auto annotation =
        net::DefineNetworkTrafficAnnotation("ph_cyber_demo_receipts", R"(
      semantics {
        sender: "ph Cybersecurity Demo"
        description: "Reads observations for a scenario from a local demo service."
        trigger: "An operator runs a scenario in the demo panel."
        data: "Random scenario identifier."
        destination: LOCAL
      }
      policy {
        cookies_allowed: NO
        setting: "Only enabled in the explicitly launched ph demo profile."
        policy_exception_justification: "Loopback-only demonstration fixture."
      })");
    loader_ = network::SimpleURLLoader::Create(std::move(request), annotation);
    loader_->SetTimeoutDuration(base::Seconds(2));
    loader_->DownloadToString(
        profile()
            ->GetDefaultStoragePartition()
            ->GetURLLoaderFactoryForBrowserProcess()
            .get(),
        base::BindOnce(&Handler::OnReceipt, base::Unretained(this), *run),
        4096);
  }

  void OnReceipt(std::string run, std::optional<std::string> response) {
    loader_.reset();
    auto evidence =
        response ? base::JSONReader::ReadDict(*response, base::JSON_PARSE_RFC)
                 : std::nullopt;
    const bool available = evidence.has_value();
    auto observed = std::move(evidence).value_or(base::DictValue());
    content::DownloadManager::DownloadVector downloads;
    profile()->GetDownloadManager()->GetAllDownloads(&downloads);
    for (const auto &item : downloads) {
      const auto &url = item->GetURL();
      std::string id;
      if (!url.SchemeIs("https") || url.port() != "8768" ||
          url.path() != "/document.pdf" ||
          !net::GetValueForKeyInQuery(url, "run", &id) || id != run) {
        continue;
      }
      if (url.host() == "documents.ph-risk-files.test" &&
          item->GetState() == download::DownloadItem::CANCELLED) {
        observed.Set("riskCancelled", true);
      }
      if (url.host() == "documents.ph-files.test" &&
          item->GetState() == download::DownloadItem::COMPLETE) {
        observed.Set("fileSaved", true);
      }
    }
    FireWebUIListener("ph-cyber-receipt",
                      base::DictValue()
                          .Set("run", run)
                          .Set("available", available)
                          .Set("evidence", std::move(observed)));
  }

  const raw_ref<CyberDemoUI> controller_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
};

} // namespace

bool IsCyberDemoProfile(const Profile *profile) {
  const auto root = profile->GetPath().DirName();
  const auto mode =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(kLabSwitch);
  return profile->IsRegularProfile() &&
         root == base::CommandLine::ForCurrentProcess()->GetSwitchValuePath(
                     "user-data-dir") &&
         root.BaseName().MaybeAsASCII() == "demo-a-team" &&
         ((mode == "local" &&
           root.DirName().BaseName().MaybeAsASCII() == "cyber-demo") ||
          (mode == "live" &&
           root.DirName().BaseName().MaybeAsASCII() == "cyber-demo-live"));
}

CyberDemoUIConfig::CyberDemoUIConfig()
    : DefaultTopChromeWebUIConfig(content::kChromeUIScheme, kCyberDemoHost) {}

bool CyberDemoUIConfig::IsWebUIEnabled(content::BrowserContext *context) {
  return IsCyberDemoProfile(Profile::FromBrowserContext(context));
}

CyberDemoUI::CyberDemoUI(content::WebUI *web_ui)
    : TopChromeWebUIController(web_ui, /*enable_chrome_send=*/true) {
  auto *source = content::WebUIDataSource::CreateAndAdd(
      web_ui->GetWebContents()->GetBrowserContext(), kCyberDemoHost);
  source->SetDefaultResource(IDR_PH_CYBER_DEMO_HTML);
  source->AddResourcePath("home.js", IDR_PH_HOME_JS);
  source->AddResourcePath("home.css", IDR_PH_HOME_CSS);
  source->AddResourcePath("dm-sans.woff2", IDR_PH_ACTIVATION_DM_SANS);
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ConnectSrc, "connect-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FrameSrc, "frame-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FormAction, "form-action 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FontSrc, "font-src 'self';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::TrustedTypes, "trusted-types vue;");
  web_ui->AddMessageHandler(std::make_unique<Handler>(*this));
}

CyberDemoUI::~CyberDemoUI() = default;

void CyberDemoUI::BindWindow(std::string window, LaunchCallback launch) {
  window_ = std::move(window);
  launch_ = std::move(launch);
}

void CyberDemoUI::Launch(const GURL &url) {
  if (launch_ && url.is_valid()) {
    launch_.Run(url);
  }
}

WEB_UI_CONTROLLER_TYPE_IMPL(CyberDemoUI)

} // namespace ph_activation
