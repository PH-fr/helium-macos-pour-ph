// ph Browser customization.
#ifndef CHROME_BROWSER_UI_PH_SIDEBAR_TAB_H_
#define CHROME_BROWSER_UI_PH_SIDEBAR_TAB_H_

#include <string>
#include <utility>

#include "base/supports_user_data.h"
#include "content/public/browser/web_contents.h"

// A durable site partition belongs to an entry, but the live tab belongs to
// the window that opened it.
class PhSidebarTab : public base::SupportsUserData::Data {
 public:
  PhSidebarTab(std::string entry, std::string pharmacy)
      : entry(std::move(entry)), pharmacy(std::move(pharmacy)) {}

  static const PhSidebarTab* From(const content::WebContents* contents) {
    return contents ? static_cast<const PhSidebarTab*>(contents->GetUserData(&kKey))
                    : nullptr;
  }

  static void Mark(content::WebContents* contents,
                   std::string entry,
                   std::string pharmacy) {
    contents->SetUserData(&kKey,
        std::make_unique<PhSidebarTab>(std::move(entry), std::move(pharmacy)));
  }

  const std::string entry;
  const std::string pharmacy;

 private:
  static inline constexpr char kKey = 0;
};

#endif  // CHROME_BROWSER_UI_PH_SIDEBAR_TAB_H_
