// ph Browser customization.
#include "chrome/browser/ui/views/toolbar/ph_cyber_demo_button.h"

#include <string>

#include "base/functional/bind.h"
#include "base/uuid.h"
#include "chrome/app/vector_icons/vector_icons.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/side_panel/side_panel_entry.h"
#include "chrome/browser/ui/side_panel/side_panel_registry.h"
#include "chrome/browser/ui/side_panel/side_panel_ui.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/side_panel/side_panel_web_ui_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_button.h"
#include "chrome/browser/ui/webui/ph_activation/cyber_demo_ui.h"
#include "chrome/grit/generated_resources.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/window_open_disposition.h"
#include "ui/views/accessibility/view_accessibility.h"

using DemoView = SidePanelWebUIViewT<ph_activation::CyberDemoUI>;
BEGIN_TEMPLATE_METADATA(DemoView, SidePanelWebUIViewT)
END_METADATA

namespace {

constexpr SidePanelEntryId kEntry = SidePanelEntryId::kPhCyberDemo;

struct DemoTab {
  base::WeakPtr<content::WebContents> contents;
  GURL destination;
};

void OpenDemoUrl(BrowserWindowInterface *browser, DemoTab &tab,
                 const GURL &url) {
  NavigateParams params(browser, url, ui::PAGE_TRANSITION_LINK);
  auto *tabs = browser->GetTabStripModel();
  const int index =
      tab.contents && tab.contents->GetVisibleURL() == tab.destination
          ? tabs->GetIndexOfWebContents(tab.contents.get())
          : TabStripModel::kNoTab;
  if (index != TabStripModel::kNoTab) {
    tabs->ActivateTabAt(index);
    params.disposition = WindowOpenDisposition::kCurrentTab;
  } else {
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
  }
  Navigate(&params);
  if (params.navigated_or_inserted_contents) {
    tab.contents = params.navigated_or_inserted_contents->GetWeakPtr();
    tab.destination = url;
  }
}

std::unique_ptr<views::View> CreatePanel(BrowserWindowInterface *browser,
                                         const std::string &window,
                                         SidePanelEntryScope &scope) {
  auto wrapper =
      std::make_unique<WebUIContentsWrapperT<ph_activation::CyberDemoUI>>(
          GURL(ph_activation::kCyberDemoUrl), browser->GetProfile(),
          IDS_SETTINGS_SECURITY);
  wrapper->GetWebUIController()->BindWindow(
      window, base::BindRepeating(&OpenDemoUrl, base::Unretained(browser),
                                  base::OwnedRef(DemoTab())));
  return std::make_unique<DemoView>(scope, base::RepeatingClosure(),
                                    base::BindRepeating(
                                        [](BrowserWindowInterface *window) {
                                          if (auto *panel =
                                                  SidePanelUI::From(window)) {
                                            panel->Close();
                                          }
                                        },
                                        base::Unretained(browser)),
                                    std::move(wrapper));
}

void TogglePanel(BrowserWindowInterface *browser) {
  auto *panel = SidePanelUI::From(browser);
  auto *registry = SidePanelRegistry::From(browser);
  if (!panel || !registry) {
    return;
  }
  const SidePanelEntryKey key(kEntry);
  if (!registry->GetEntryForKey(key)) {
    auto entry = std::make_unique<SidePanelEntry>(
        key,
        base::BindRepeating(&CreatePanel, base::Unretained(browser),
                            base::Uuid::GenerateRandomV4().AsLowercaseString()),
        base::NullCallback());
    entry->set_should_show_header(false);
    entry->set_should_show_ephemerally_in_toolbar(false);
    registry->Register(std::move(entry));
  }
  panel->Toggle(key, SidePanelOpenTrigger::kToolbarButton);
}

} // namespace

std::unique_ptr<ToolbarButton>
CreatePhCyberDemoButton(BrowserWindowInterface *browser) {
  if (!ph_activation::IsCyberDemoProfile(browser->GetProfile())) {
    return nullptr;
  }
  auto button = std::make_unique<ToolbarButton>(
      base::BindRepeating(&TogglePanel, base::Unretained(browser)));
  button->SetVectorIcon(kPrivacyTipIcon);
  button->SetTooltipText(u"Démo cybersécurité");
  button->GetViewAccessibility().SetName(u"Démo cybersécurité");
  return button;
}
