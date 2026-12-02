// ph Browser customization.
#ifndef CHROME_BROWSER_UI_VIEWS_TABS_PH_SIDEBAR_TAB_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_TABS_PH_SIDEBAR_TAB_VIEW_H_

#include "chrome/browser/ui/ph_sidebar_tab.h"
#include "chrome/browser/ui/views/tabs/tab.h"
#include "components/tabs/public/tab_interface.h"

inline bool IsPhSidebarTab(const Tab* view) {
  const auto* tab = view ? view->tab_handle().Get() : nullptr;
  return tab && PhSidebarTab::From(tab->GetContents());
}

#endif  // CHROME_BROWSER_UI_VIEWS_TABS_PH_SIDEBAR_TAB_VIEW_H_
