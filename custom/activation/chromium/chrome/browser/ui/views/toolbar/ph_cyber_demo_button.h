// ph Browser customization.
#ifndef CHROME_BROWSER_UI_VIEWS_TOOLBAR_PH_CYBER_DEMO_BUTTON_H_
#define CHROME_BROWSER_UI_VIEWS_TOOLBAR_PH_CYBER_DEMO_BUTTON_H_

#include <memory>

class BrowserWindowInterface;
class ToolbarButton;

std::unique_ptr<ToolbarButton>
CreatePhCyberDemoButton(BrowserWindowInterface *browser);

#endif // CHROME_BROWSER_UI_VIEWS_TOOLBAR_PH_CYBER_DEMO_BUTTON_H_
