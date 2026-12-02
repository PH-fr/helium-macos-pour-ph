// ph Browser customization.
#include "chrome/browser/ui/webui/ph_activation/activation_ui.h"

#include <memory>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "components/ph_activation/activation_service.h"
#include "components/ph_activation/grit/ph_activation_resources.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace ph_activation {
namespace {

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
  }

 private:
  void OnJavascriptDisallowed() override { observation_ = {}; }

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
    FireWebUIListener("ph-home-state",
                      service ? service->GetHomeState() :
                                base::DictValue().Set("status", "unavailable"));
  }

  base::CallbackListSubscription observation_;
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
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ImgSrc, "img-src 'self' data:;");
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
