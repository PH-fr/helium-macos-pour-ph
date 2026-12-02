// ph Browser customization.
#ifndef CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_ACTIVATION_UI_H_
#define CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_ACTIVATION_UI_H_

#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"

namespace ph_activation {

class ActivationUI : public content::WebUIController {
 public:
  explicit ActivationUI(content::WebUI* web_ui);
  ~ActivationUI() override;
};

class ActivationUIConfig : public content::DefaultWebUIConfig<ActivationUI> {
 public:
  ActivationUIConfig();
  bool IsWebUIEnabled(content::BrowserContext* context) override;
};

class HomeUI : public content::WebUIController {
 public:
  explicit HomeUI(content::WebUI* web_ui);
  ~HomeUI() override;
};

class HomeUIConfig : public content::DefaultWebUIConfig<HomeUI> {
 public:
  HomeUIConfig();
  bool IsWebUIEnabled(content::BrowserContext* context) override;
};

}  // namespace ph_activation
#endif  // CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_ACTIVATION_UI_H_
