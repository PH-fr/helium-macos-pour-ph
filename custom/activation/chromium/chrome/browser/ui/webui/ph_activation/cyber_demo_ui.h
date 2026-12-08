// ph Browser customization.
#ifndef CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_CYBER_DEMO_UI_H_
#define CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_CYBER_DEMO_UI_H_

#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "chrome/browser/ui/webui/top_chrome/top_chrome_web_ui_controller.h"
#include "chrome/browser/ui/webui/top_chrome/top_chrome_webui_config.h"

class GURL;
class Profile;

namespace ph_activation {

inline constexpr char kCyberDemoHost[] = "ph-cyber-demo.top-chrome";
inline constexpr char kCyberDemoUrl[] = "chrome://ph-cyber-demo.top-chrome/";

bool IsCyberDemoProfile(const Profile *profile);

class CyberDemoUI : public TopChromeWebUIController {
public:
  using LaunchCallback = base::RepeatingCallback<void(const GURL &)>;

  explicit CyberDemoUI(content::WebUI *web_ui);
  ~CyberDemoUI() override;

  static constexpr std::string_view GetWebUIName() { return "PhCyberDemo"; }

  void BindWindow(std::string window, LaunchCallback launch);
  void Launch(const GURL &url);

  const std::string &window() const { return window_; }

  WEB_UI_CONTROLLER_TYPE_DECL();

private:
  std::string window_;
  LaunchCallback launch_;
};

class CyberDemoUIConfig : public DefaultTopChromeWebUIConfig<CyberDemoUI> {
public:
  CyberDemoUIConfig();
  bool IsWebUIEnabled(content::BrowserContext *context) override;
};

} // namespace ph_activation
#endif // CHROME_BROWSER_UI_WEBUI_PH_ACTIVATION_CYBER_DEMO_UI_H_
