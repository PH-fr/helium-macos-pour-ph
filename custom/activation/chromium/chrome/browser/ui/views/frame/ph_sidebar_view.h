// ph Browser customization.
#ifndef CHROME_BROWSER_UI_VIEWS_FRAME_PH_SIDEBAR_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_FRAME_PH_SIDEBAR_VIEW_H_

#include <memory>
#include <string>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "ui/views/accessible_pane_view.h"

class BrowserView;
class PhAppIconLoader;
class TabStripModel;

namespace views {
class Button;
}

class PhSidebarView : public views::AccessiblePaneView,
                      public TabStripModelObserver {
  METADATA_HEADER(PhSidebarView, views::AccessiblePaneView)

 public:
  static constexpr int kWidth = 52;

  PhSidebarView(BrowserView* browser_view,
                views::View* catalog,
                base::RepeatingCallback<void(bool)> dim_tab_strips);
  ~PhSidebarView() override;

  void Layout(PassKey) override;
  void OnTabStripModelChanged(TabStripModel* model,
                              const TabStripModelChange& change,
                              const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab, TabChangeType change_type) override;

 private:
  void Update();
  void Rebuild();
  void UpdateSelection();
  void CloseMissingTabs();
  void Open(std::string entry);
  void ShowCatalog();
  void CloseCatalog();

  const raw_ptr<BrowserView> browser_view_;
  const raw_ptr<views::View> catalog_;
  const base::RepeatingCallback<void(bool)> dim_tab_strips_;
  std::unique_ptr<PhAppIconLoader> icons_;
  raw_ptr<views::Button> home_ = nullptr;
  raw_ptr<views::Button> protection_ = nullptr;
  raw_ptr<views::View> services_ = nullptr;
  raw_ptr<views::View> apps_ = nullptr;
  raw_ptr<views::Button> add_ = nullptr;
  base::DictValue sidebar_;
  base::CallbackListSubscription observation_;
  base::WeakPtrFactory<PhSidebarView> weak_{this};
};

#endif  // CHROME_BROWSER_UI_VIEWS_FRAME_PH_SIDEBAR_VIEW_H_
