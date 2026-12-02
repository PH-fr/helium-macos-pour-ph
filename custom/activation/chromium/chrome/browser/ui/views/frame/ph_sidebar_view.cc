// ph Browser customization.
#include "chrome/browser/ui/views/frame/ph_sidebar_view.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/i18n/string_search.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/color/chrome_color_id.h"
#include "chrome/browser/ui/ph_sidebar_tab.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/ph_activation/activation_service.h"
#include "components/ph_activation/grit/ph_activation_resources.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition_config.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_types.h"
#include "ui/color/color_id.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/separator.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/layout_manager_base.h"
#include "ui/views/style/typography.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace {

constexpr int kMaxRailSlots = 5;
constexpr int kRailButtonSize = 38;
constexpr int kRailSpacing = 4;
constexpr int kRailBottomInset = 6;

const base::ListValue& Entries(const base::DictValue& data, bool apps) {
  static const base::NoDestructor<base::ListValue> empty;
  const auto* entries = data.FindList(apps ? "apps" : "services");
  return entries ? *entries : *empty;
}

const base::DictValue* FindEntry(const base::DictValue& data,
                                std::string_view key) {
  const bool app = key.starts_with("app:");
  const auto id = key.substr(app ? 4 : 8);
  for (const auto& value : Entries(data, app)) {
    if (*value.GetDict().FindString("id") == id) {
      return &value.GetDict();
    }
  }
  return nullptr;
}

std::u16string Name(const base::DictValue& entry) {
  return base::UTF8ToUTF16(*entry.FindString("name"));
}

views::BoxLayout* Stack(views::View* view,
                        gfx::Insets insets = {},
                        int spacing = 4) {
  return view->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, insets, spacing));
}

class EntryButton : public views::MdTextButton {
  METADATA_HEADER(EntryButton, views::MdTextButton)

 public:
  EntryButton(std::string key, std::u16string label, PressedCallback callback)
      : MdTextButton(std::move(callback), Initials(label)), key(std::move(key)) {
    SetTooltipText(label);
    GetViewAccessibility().SetName(label);
    GetViewAccessibility().SetRole(ax::mojom::Role::kTab);
    SetCustomPadding(gfx::Insets(0));
    SetPreferredSize(gfx::Size(38, 38));
  }

  void Select(bool selected) {
    SetStyle(selected ? ui::ButtonStyle::kTonal : ui::ButtonStyle::kText);
    GetViewAccessibility().SetIsSelected(selected);
  }

  void SetFavicon(const gfx::Image& favicon) {
    if (!favicon.IsEmpty()) {
      SetImageModel(STATE_NORMAL, ui::ImageModel::FromImage(favicon));
      SetText(u"");
    }
  }

  const std::string key;

 private:
  static std::u16string Initials(const std::u16string& label) {
    auto initials = label.substr(0, 1);
    const auto space = label.find(u' ');
    if (space != std::u16string::npos && space + 1 < label.size()) {
      initials += label[space + 1];
    }
    return initials;
  }
};

BEGIN_METADATA(EntryButton)
END_METADATA

class RailGroup : public views::View, public ui::SimpleMenuModel::Delegate {
  METADATA_HEADER(RailGroup, views::View)

 public:
  using OpenEntry = base::RepeatingCallback<void(std::string)>;

  RailGroup(bool apps, OpenEntry open)
      : prefix_(apps ? "app:" : "service:"), open_(std::move(open)) {
    overflow_ = AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&RailGroup::ShowOverflow, base::Unretained(this)),
        u"…"));
    overflow_->SetCustomPadding(gfx::Insets(0));
    overflow_->SetStyle(ui::ButtonStyle::kText);
    auto label = apps ? u"Autres applications" : u"Autres services";
    overflow_->SetTooltipText(label);
    overflow_->GetViewAccessibility().SetName(label);
    overflow_->SetVisible(false);
  }

  void SetEntries(const base::ListValue& entries) {
    menu_runner_.reset();
    for (auto* button : buttons_) {
      RemoveChildViewT(button);
    }
    buttons_.clear();
    entries_.clear();
    for (const auto& value : entries) {
      const auto& entry = value.GetDict();
      auto& [key, name] = entries_.emplace_back(
          prefix_ + *entry.FindString("id"), Name(entry));
      if (buttons_.size() < kMaxRailSlots) {
        buttons_.push_back(AddChildView(std::make_unique<EntryButton>(
            key, name, base::BindRepeating(open_, key))));
      }
    }
    InvalidateLayout();
  }

  int wanted_slots() const {
    return std::min(static_cast<int>(entries_.size()), kMaxRailSlots);
  }

  void SetSlots(int slots) {
    if (slots_ != slots) {
      slots_ = slots;
      InvalidateLayout();
    }
  }

  void Select(std::string_view key) {
    for (auto* button : buttons_) {
      button->Select(button->key == key);
    }
  }

  void SetFavicon(std::string_view key, const gfx::Image& image) {
    for (auto* button : buttons_) {
      if (button->key == key) {
        button->SetFavicon(image);
        break;
      }
    }
  }

 private:
  int visible_entries() const {
    return slots_ < static_cast<int>(entries_.size())
               ? std::max(0, slots_ - 1)
               : slots_;
  }

  void Layout(PassKey) override {
    int index = 0;
    for (auto* button : buttons_) {
      button->SetVisible(index < visible_entries());
      button->SetBounds(0, index * (kRailButtonSize + kRailSpacing), width(),
                        kRailButtonSize);
      ++index;
    }
    overflow_->SetVisible(slots_ > visible_entries());
    overflow_->SetBounds(0, visible_entries() * (kRailButtonSize + kRailSpacing),
                         width(), kRailButtonSize);
    LayoutSuperclass<views::View>(this);
  }

  void ShowOverflow() {
    menu_runner_.reset();
    menu_.Clear();
    for (int i = visible_entries(); i < static_cast<int>(entries_.size()); ++i) {
      menu_.AddItem(i, entries_[i].second);
    }
    menu_runner_ = std::make_unique<views::MenuRunner>(
        &menu_, views::MenuRunner::CONTEXT_MENU);
    menu_runner_->RunMenuAt(GetWidget(), nullptr, overflow_->GetBoundsInScreen(),
                            views::MenuAnchorPosition::kTopRight,
                            ui::mojom::MenuSourceType::kMouse);
  }

  void ExecuteCommand(int id, int flags) override {
    open_.Run(entries_[id].first);
  }

  const std::string prefix_;
  const OpenEntry open_;
  raw_ptr<views::MdTextButton> overflow_ = nullptr;
  std::vector<std::pair<std::string, std::u16string>> entries_;
  std::vector<EntryButton*> buttons_;
  ui::SimpleMenuModel menu_{this};
  std::unique_ptr<views::MenuRunner> menu_runner_;
  int slots_ = 0;
};

BEGIN_METADATA(RailGroup)
END_METADATA

class CatalogGridLayout : public views::LayoutManagerBase {
 private:
  views::ProposedLayout CalculateProposedLayout(
      const views::SizeBounds& available) const override {
    constexpr int kCardWidth = 144;
    constexpr int kCardHeight = 126;
    constexpr int kGap = 12;
    const int width = available.width().value_or(5 * kCardWidth + 4 * kGap);
    const int columns = std::max(1, (width + kGap) / (kCardWidth + kGap));
    const int card_width = std::max(0, (width - (columns - 1) * kGap) / columns);
    views::ProposedLayout layout;
    int index = 0;
    for (const auto& child : host_view()->children()) {
      layout.child_layouts.emplace_back(
          child.get(), true,
          gfx::Rect((index % columns) * (card_width + kGap),
                    (index / columns) * (kCardHeight + kGap), card_width,
                    kCardHeight));
      ++index;
    }
    const int rows = (index + columns - 1) / columns;
    layout.host_size = gfx::Size(width, std::max(0, rows * (kCardHeight + kGap) - kGap));
    return layout;
  }
};

class AppCatalog : public views::View,
                   public views::TextfieldController {
  METADATA_HEADER(AppCatalog, views::View)

 public:
  using OpenApp = base::RepeatingCallback<void(std::string)>;

  AppCatalog(OpenApp open_app, base::RepeatingClosure close)
      : open_app_(std::move(open_app)), close_(std::move(close)) {
    SetBackground(views::CreateSolidBackground(ui::kColorDialogBackground));
    AddAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE));
    auto* layout = Stack(this, gfx::Insets::VH(16, 24), 14);
    auto* header = AddChildView(std::make_unique<views::View>());
    auto* header_layout = header->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 12));
    header_layout->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* title = header->AddChildView(std::make_unique<views::Label>(
        u"Catalogue d’applications", views::style::CONTEXT_DIALOG_TITLE));
    title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    header_layout->SetFlexForView(title, 1);
    auto* dismiss = header->AddChildView(
        std::make_unique<views::MdTextButton>(close_, u"×"));
    dismiss->SetStyle(ui::ButtonStyle::kText);
    dismiss->SetTooltipText(u"Fermer le catalogue");
    dismiss->GetViewAccessibility().SetName(u"Fermer le catalogue");
    AddChildView(std::make_unique<views::Separator>());

    auto* body = AddChildView(std::make_unique<views::View>());
    layout->SetFlexForView(body, 1);
    auto* columns = body->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 24));
    auto* category_scroll = body->AddChildView(std::make_unique<views::ScrollView>());
    category_scroll->SetPreferredSize(gfx::Size(160, 0));
    category_scroll->SetHorizontalScrollBarMode(views::ScrollView::ScrollBarMode::kDisabled);
    categories_ = category_scroll->SetContents(std::make_unique<views::View>());
    Stack(categories_, {}, 6);

    auto* main = body->AddChildView(std::make_unique<views::View>());
    columns->SetFlexForView(main, 1);
    auto* main_layout = Stack(main, {}, 12);
    auto* controls = main->AddChildView(std::make_unique<views::View>());
    controls->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal));
    search_ = controls->AddChildView(std::make_unique<views::Textfield>());
    search_->SetPlaceholderText(u"Rechercher une application");
    search_->GetViewAccessibility().SetName(u"Rechercher une application");
    search_->set_controller(this);
    search_->SetDefaultWidthInChars(28);
    SetCategories();

    status_ = main->AddChildView(std::make_unique<views::Label>());
    status_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    retry_ = main->AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AppCatalog::Load, weak_.GetWeakPtr()), u"Réessayer"));
    retry_->SetVisible(false);

    auto* scroll = main->AddChildView(std::make_unique<views::ScrollView>());
    scroll->SetHorizontalScrollBarMode(views::ScrollView::ScrollBarMode::kDisabled);
    scroll->ClipHeightTo(0, 0);
    main_layout->SetFlexForView(scroll, 1);
    results_ = scroll->SetContents(std::make_unique<views::View>());
    results_->SetLayoutManager(std::make_unique<CatalogGridLayout>());
  }

  void Load() {
    retry_->SetVisible(false);
    status_->SetText(u"Chargement…");
    status_->SetVisible(true);
    auto* service = ph_activation::ActivationService::Get();
    if (!service) {
      Failed(base::BindRepeating(&AppCatalog::Load, weak_.GetWeakPtr()));
      return;
    }
    service->FetchAppCatalog(
        base::BindOnce(&AppCatalog::Loaded, weak_.GetWeakPtr()));
  }

  views::View* search() const { return search_; }

  bool AcceleratorPressed(const ui::Accelerator&) override {
    close_.Run();
    return true;
  }

  void ContentsChanged(views::Textfield*, const std::u16string&) override {
    Render();
  }

 private:
  void Loaded(std::optional<base::DictValue> data) {
    if (!data) {
      Failed(base::BindRepeating(&AppCatalog::Load, weak_.GetWeakPtr()));
      return;
    }
    data_ = std::move(*data);
    SetCategories();
    Render();
  }

  void SetCategories() {
    std::set<std::u16string> options;
    for (const auto& value : Entries(data_, true)) {
      options.insert(base::UTF8ToUTF16(*value.GetDict().FindString("category")));
    }
    categories_->RemoveAllChildViews();
    auto* heading = categories_->AddChildView(std::make_unique<views::Label>(
        u"Catégories", views::style::CONTEXT_LABEL, views::style::STYLE_PRIMARY));
    heading->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    AddCategory({}, u"Toutes les applications");
    for (const auto& category : options) {
      AddCategory(category, category);
    }
  }

  void AddCategory(std::u16string category, const std::u16string& label) {
    auto* button = categories_->AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AppCatalog::Filter, weak_.GetWeakPtr(), category),
        label));
    button->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    button->SetStyle(category == category_ ? ui::ButtonStyle::kTonal
                                            : ui::ButtonStyle::kText);
  }

  void Filter(std::u16string category) {
    category_ = std::move(category);
    for (const auto& child : categories_->children()) {
      if (auto* button = views::AsViewClass<views::MdTextButton>(child.get())) {
        const auto label = category_.empty() ? u"Toutes les applications"
                                              : category_;
        button->SetStyle(button->GetText() == label ? ui::ButtonStyle::kTonal
                                                    : ui::ButtonStyle::kText);
      }
    }
    Render();
  }

  void Failed(base::RepeatingClosure retry) {
    status_->SetText(u"Connexion à ph.fr indisponible.");
    status_->SetVisible(true);
    retry_->SetCallback(std::move(retry));
    retry_->SetVisible(true);
  }

  void Render() {
    if (!results_) {
      return;
    }
    results_->RemoveAllChildViews();
    const auto* service = ph_activation::ActivationService::Get();
    if (!service || !service->HasSidebar()) {
      return;
    }
    for (const auto& value : Entries(data_, true)) {
      const auto& app = value.GetDict();
      const auto& id = *app.FindString("id");
      auto name = Name(app);
      if ((!search_->GetText().empty() &&
           !base::i18n::StringSearchIgnoringCaseAndAccents(
               std::u16string(search_->GetText()), name, nullptr, nullptr)) ||
          (!category_.empty() && category_ !=
               base::UTF8ToUTF16(*app.FindString("category")))) {
        continue;
      }
      bool added = FindEntry(service->sidebar(), "app:" + id) != nullptr;
      auto* tile = results_->AddChildView(std::make_unique<views::View>());
      tile->SetBackground(views::CreateRoundedRectBackground(
          ui::kColorButtonBackground, 10));
      auto* tile_layout = Stack(tile, gfx::Insets(12), 6);
      tile_layout->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);
      auto* icon = tile->AddChildView(std::make_unique<views::Label>(
          name.substr(0, 1), views::style::CONTEXT_DIALOG_TITLE));
      icon->SetBackground(views::CreateRoundedRectBackground(
          ui::kColorButtonBackgroundTonal, 8));
      icon->SetPreferredSize(gfx::Size(36, 36));
      icon->GetViewAccessibility().SetIsIgnored(true);
      auto* label = tile->AddChildView(std::make_unique<views::Label>(name));
      label->SetTooltipText(name);
      auto* button = tile->AddChildView(std::make_unique<views::MdTextButton>(
          base::BindRepeating(&AppCatalog::Change, weak_.GetWeakPtr(), id, !added),
          added ? u"Retirer" : u"Ajouter"));
      button->GetViewAccessibility().SetName(
          base::StrCat({button->GetText(), u" ", name}));
      button->SetEnabled(!pending_);
    }
    if (!pending_ && !retry_->GetVisible() && !data_.empty()) {
      status_->SetText(results_->children().empty() ? u"Aucun résultat" : u"");
    }
    status_->SetVisible(!status_->GetText().empty());
  }

  void Change(std::string id, bool add) {
    auto* service = ph_activation::ActivationService::Get();
    if (pending_ || !service) {
      return;
    }
    retry_->SetVisible(false);
    pending_ = true;
    status_->SetText(u"Enregistrement…");
    status_->SetVisible(true);
    for (const auto& row : results_->children()) {
      row->children().back()->SetEnabled(false);
    }
    service->UpdateSidebarApp(
        id, add, base::BindOnce(&AppCatalog::Changed, weak_.GetWeakPtr(), id, add));
  }

  void Changed(std::string id, bool add, std::optional<base::DictValue> state) {
    pending_ = false;
    if (!state) {
      Failed(base::BindRepeating(&AppCatalog::Change, weak_.GetWeakPtr(), id, add));
    }
    // Let the pressed button finish processing its event before rebuilding.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&AppCatalog::Render, weak_.GetWeakPtr()));
    if (state && add && IsDrawn()) {
      close_.Run();
      open_app_.Run("app:" + id);
    }
  }

  const OpenApp open_app_;
  const base::RepeatingClosure close_;
  base::DictValue data_;
  std::u16string category_;
  raw_ptr<views::Textfield> search_ = nullptr;
  raw_ptr<views::View> categories_ = nullptr;
  raw_ptr<views::Label> status_ = nullptr;
  raw_ptr<views::MdTextButton> retry_ = nullptr;
  raw_ptr<views::View> results_ = nullptr;
  bool pending_ = false;
  base::WeakPtrFactory<AppCatalog> weak_{this};
};

BEGIN_METADATA(AppCatalog)
END_METADATA

}  // namespace

PhSidebarView::PhSidebarView(BrowserView* browser_view,
                             views::View* logo,
                             views::View* catalog,
                             base::RepeatingCallback<void(bool)> dim_tab_strips)
    : browser_view_(browser_view),
      logo_(logo),
      catalog_(catalog),
      dim_tab_strips_(std::move(dim_tab_strips)) {
  SetVisible(false);
  SetPreferredSize(gfx::Size(kWidth, 0));
  SetBackground(views::CreateSolidBackground(kColorToolbar));
  GetViewAccessibility().SetName(u"Services et applications");
  const auto open = base::BindRepeating(&PhSidebarView::Open, weak_.GetWeakPtr());
  services_ = AddChildView(std::make_unique<RailGroup>(false, open));
  apps_ = AddChildView(std::make_unique<RailGroup>(true, open));
  auto* button = AddChildView(std::make_unique<views::MdTextButton>(
      base::BindRepeating(&PhSidebarView::ShowCatalog, weak_.GetWeakPtr()), u"+"));
  button->SetPreferredSize(gfx::Size(38, 38));
  button->SetCustomPadding(gfx::Insets(0));
  button->SetStyle(ui::ButtonStyle::kText);
  button->SetTooltipText(u"Ajouter une application");
  button->GetViewAccessibility().SetName(u"Ajouter une application");
  add_ = button;

  browser_view_->browser()->GetTabStripModel()->AddObserver(this);
  if (auto* service = ph_activation::ActivationService::Get()) {
    observation_ = service->Observe(
        base::BindRepeating(&PhSidebarView::Update, weak_.GetWeakPtr()));
  }
  Update();
}

PhSidebarView::~PhSidebarView() = default;

std::unique_ptr<views::View> PhSidebarView::CreateLogo() {
  auto logo = std::make_unique<views::ImageView>(ui::ImageModel::FromImage(
      ui::ResourceBundle::GetSharedInstance().GetImageNamed(IDR_PH_SIDEBAR_LOGO)));
  logo->SetImageSize(gfx::Size(36, 18));
  logo->SetBackground(views::CreateSolidBackground(kColorToolbar));
  logo->GetViewAccessibility().SetName(u"ph.fr");
  logo->SetVisible(false);
  return logo;
}

void PhSidebarView::Layout(PassKey) {
  auto* services = static_cast<RailGroup*>(services_.get());
  auto* apps = static_cast<RailGroup*>(apps_.get());
  constexpr int step = kRailButtonSize + kRailSpacing;
  const int add_y = std::max(0, height() - kRailBottomInset - kRailButtonSize);
  const int available = add_y / step;
  int upper = std::min(services->wanted_slots(), (available + 1) / 2);
  const int lower = std::min(apps->wanted_slots(), available - upper);
  upper = std::min(services->wanted_slots(), available - lower);
  const auto group_height = [](int slots) {
    return slots > 0 ? slots * step - kRailSpacing : 0;
  };
  constexpr int inset = 6;
  const int button_width = std::max(0, width() - 2 * inset);
  services->SetSlots(upper);
  services->SetBounds(inset, 0, button_width, group_height(upper));
  apps->SetSlots(lower);
  apps->SetBounds(inset,
                  std::max(0, add_y - kRailSpacing - group_height(lower)),
                  button_width, group_height(lower));
  add_->SetBounds(inset, add_y, button_width, kRailButtonSize);
  LayoutSuperclass<views::AccessiblePaneView>(this);
}

void PhSidebarView::Update() {
  auto* service = ph_activation::ActivationService::Get();
  const bool active = service && service->HasSidebar();
  const bool visible = active && browser_view_->GetIsNormalType();
  if (visible != GetVisible()) {
    SetVisible(visible);
    logo_->SetVisible(visible);
    browser_view_->InvalidateLayout();
  }
  auto next = active ? service->sidebar().Clone() : base::DictValue();
  const auto* pharmacy = sidebar_.FindString("pharmacy_id");
  const bool pharmacy_changed = pharmacy &&
      (!next.FindString("pharmacy_id") ||
       *pharmacy != *next.FindString("pharmacy_id"));
  if (sidebar_ != next) {
    sidebar_ = std::move(next);
    Rebuild();
    CloseMissingTabs();
  }
  if (!visible || pharmacy_changed) {
    CloseCatalog();
  }
}

void PhSidebarView::Rebuild() {
  static_cast<RailGroup*>(services_.get())->SetEntries(Entries(sidebar_, false));
  static_cast<RailGroup*>(apps_.get())->SetEntries(Entries(sidebar_, true));
  for (auto* tab : *browser_view_->browser()->GetTabStripModel()) {
    OnTabChangedAt(tab, TabChangeType::kAll);
  }
  UpdateSelection();
  InvalidateLayout();
}

void PhSidebarView::UpdateSelection() {
  const auto* active = PhSidebarTab::From(
      browser_view_->browser()->GetTabStripModel()->GetActiveWebContents());
  for (auto* list : {services_.get(), apps_.get()}) {
    static_cast<RailGroup*>(list)->Select(active ? active->entry : std::string_view());
  }
  dim_tab_strips_.Run(active != nullptr);
}

void PhSidebarView::OnTabStripModelChanged(
    TabStripModel* model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (selection.active_tab_changed()) {
    CloseCatalog();
    UpdateSelection();
  }
}

void PhSidebarView::OnTabChangedAt(tabs::TabInterface* tab, TabChangeType) {
  auto* contents = tab->GetContents();
  const auto* tag = PhSidebarTab::From(contents);
  if (!tag) {
    return;
  }
  auto* driver = favicon::ContentFaviconDriver::FromWebContents(contents);
  if (!driver || !driver->FaviconIsValid()) {
    return;
  }
  auto* list = tag->entry.starts_with("app:") ? apps_.get() : services_.get();
  static_cast<RailGroup*>(list)->SetFavicon(tag->entry, driver->GetFavicon());
}

void PhSidebarView::CloseMissingTabs() {
  auto* model = browser_view_->browser()->GetTabStripModel();
  const auto* pharmacy = sidebar_.FindString("pharmacy_id");
  for (int i = model->count() - 1; i >= 0; --i) {
    const auto* tag = PhSidebarTab::From(model->GetWebContentsAt(i));
    if (tag && (!pharmacy || tag->pharmacy != *pharmacy ||
                !FindEntry(sidebar_, tag->entry))) {
      model->CloseWebContentsAt(i, TabCloseTypes::CLOSE_NONE);
    }
  }
}

void PhSidebarView::Open(std::string entry) {
  const auto* row = FindEntry(sidebar_, entry);
  const auto* pharmacy = sidebar_.FindString("pharmacy_id");
  if (!row || !pharmacy) {
    return;
  }
  auto* browser = browser_view_->browser();
  auto* model = browser->GetTabStripModel();
  for (int i = 0; i < model->count(); ++i) {
    const auto* tag = PhSidebarTab::From(model->GetWebContentsAt(i));
    if (tag && tag->entry == entry && tag->pharmacy == *pharmacy) {
      model->ActivateTabAt(i);
      return;
    }
  }
  const bool home = entry == "service:home";
  GURL url(home ? ph_activation::kHomeUrl : *row->FindString("url"));
  auto* profile = browser->GetProfile();
  auto site_instance = home
      ? content::SiteInstance::CreateForURL(profile, url)
      : content::SiteInstance::CreateForFixedStoragePartition(
            profile, url, content::StoragePartitionConfig::Create(
                profile, "phsidebar", *pharmacy + "-" + entry, false));
  auto contents = content::WebContents::Create(
      content::WebContents::CreateParams(profile, site_instance));
  auto* page = contents.get();
  PhSidebarTab::Mark(page, std::move(entry), *pharmacy);
  model->InsertWebContentsAt(model->count(), std::move(contents),
                             AddTabTypes::ADD_ACTIVE | AddTabTypes::ADD_FORCE_INDEX);
  page->GetController().LoadURL(url, content::Referrer(),
                                ui::PAGE_TRANSITION_AUTO_BOOKMARK, {});
}

void PhSidebarView::ShowCatalog() {
  if (catalog_->GetVisible()) {
    return;
  }
  catalog_->RemoveAllChildViews();
  auto* page = catalog_->AddChildView(std::make_unique<AppCatalog>(
      base::BindRepeating(&PhSidebarView::Open, weak_.GetWeakPtr()),
      base::BindRepeating(&PhSidebarView::CloseCatalog, weak_.GetWeakPtr())));
  catalog_->SetVisible(true);
  browser_view_->InvalidateLayout();
  page->search()->RequestFocus();
  page->Load();
}

void PhSidebarView::CloseCatalog() {
  if (catalog_->GetVisible()) {
    catalog_->SetVisible(false);
    browser_view_->InvalidateLayout();
    add_->RequestFocus();
  }
}

BEGIN_METADATA(PhSidebarView)
END_METADATA
