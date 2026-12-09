// ph Browser customization.
#include "chrome/browser/ui/views/frame/ph_sidebar_view.h"

#include <algorithm>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/containers/lru_cache.h"
#include "base/functional/bind.h"
#include "base/i18n/string_search.h"
#include "base/json/string_escape.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/ph_sidebar_tab.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/ph_activation/activation_service.h"
#include "components/ph_activation/grit/ph_activation_resources.h"
#include "components/tabs/public/tab_interface.h"
#include "components/vector_icons/vector_icons.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/ph_url_scheme.h"
#include "content/public/common/url_constants.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_types.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/size_f.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/animation/ink_drop.h"
#include "ui/views/animation/ink_drop_host.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/highlight_path_generator.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/separator.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/layout/layout_manager_base.h"
#include "ui/views/style/typography.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace {

constexpr std::string_view kAppIconBase =
    "https://seven-cdn.s3.eu-west-par.io.cloud.ovh.net/media/app/";
constexpr std::string_view kBundledAppIconPath = "/images/browser-apps/";
constexpr size_t kMaxIconBytes = 4 * 1024 * 1024;
constexpr size_t kMaxIconRequests = 4;
constexpr int kDecodedIconSize = 72;
constexpr int kMaxDecodeAttempts = 2;
constexpr auto kDecoderTimeout = base::Seconds(3);
constexpr auto kDecoderIdleDelay = base::Seconds(1);

constexpr auto kAppIconTraffic = net::DefineNetworkTrafficAnnotation(
    "ph_app_catalog_icons", R"(
      semantics {
        sender: "ph application catalogue"
        description: "Loads the public logos of visible applications in the ph catalogue and sidebar."
        trigger: "A user opens or filters the catalogue, or a shortcut is visible in the sidebar."
        data: "The public icon filename. No account or installation data."
        destination: OTHER
        destination_other: "The ph.fr origin or its public icon CDN hosted by OVHcloud."
      }
      policy {
        cookies_allowed: NO
        setting: "Available in ph after browser activation."
        policy_exception_justification: "Only used to render public catalogue imagery."
      })");

std::string_view AppIconMime(std::string_view filename) {
  if (filename.ends_with(".svg")) return "image/svg+xml";
  if (filename.ends_with(".png")) return "image/png";
  if (filename.ends_with(".jpg") || filename.ends_with(".jpeg")) return "image/jpeg";
  if (filename.ends_with(".webp")) return "image/webp";
  if (filename.ends_with(".avif")) return "image/avif";
  return {};
}

gfx::Size FitIcon(const gfx::ImageSkia& image, int size) {
  const float scale = static_cast<float>(size) /
                      std::max(image.width(), image.height());
  return gfx::Size(std::max(1, static_cast<int>(image.width() * scale)),
                   std::max(1, static_cast<int>(image.height() * scale)));
}

bool HasSagittaIcon(const base::DictValue& app) {
  const auto* filename = app.FindString("icon_filename");
  return filename && filename->starts_with("sagitta-");
}

gfx::ImageSkia CreateSagittaIcon(const gfx::ImageSkia& image, int size) {
  const int radius = size / 5;
  const int artwork_size =
      image.width() == image.height() ? size : size - radius;
  const auto artwork = gfx::ImageSkiaOperations::CreateResizedImage(
      image, skia::ImageOperations::RESIZE_BEST, FitIcon(image, artwork_size));
  const auto tile = gfx::ImageSkiaOperations::CreateImageWithRoundRectBackground(
      gfx::SizeF(size, size), radius, SkColorSetRGB(0xf6, 0xf8, 0xf7), artwork);
  return gfx::ImageSkiaOperations::CreateImageWithRoundRectClip(radius, tile);
}

}  // namespace

class PhAppIconLoader : public content::WebContentsObserver {
 public:
  using Reply = base::OnceCallback<void(const gfx::ImageSkia&)>;

  explicit PhAppIconLoader(Profile* profile) : profile_(profile) {}

  base::WeakPtr<PhAppIconLoader> GetWeakPtr() { return weak_.GetWeakPtr(); }

  void Load(const base::DictValue& app, Reply reply) {
    const auto* filename = app.FindString("icon_filename");
    const auto* address = app.FindString("icon_url");
    if (!filename || !address || filename->empty() || filename->size() > 160 ||
        !std::ranges::all_of(*filename, [](char c) {
          return base::IsAsciiAlphaNumeric(c) || c == '.' || c == '_' || c == '-';
        })) {
      return;
    }
    const auto mime = AppIconMime(*filename);
    if (mime.empty()) {
      return;
    }
    const GURL url(*address);
    if (*address != base::StrCat({kAppIconBase, *filename})) {
      const auto* service = ph_activation::ActivationService::Get();
      const GURL origin = service ? service->GetHomeOrigin() : GURL();
      if (!origin.is_valid() ||
          *address != origin.Resolve(base::StrCat({kBundledAppIconPath, *filename}))
                          .spec()) {
        return;
      }
    }
    if (auto hit = cache_.Get(url); hit != cache_.end()) {
      std::move(reply).Run(hit->second);
      return;
    }
    if (const auto found = active_.find(url); found != active_.end()) {
      auto& replies = found->second.replies;
      std::erase_if(replies, [](const Reply& reply) { return reply.IsCancelled(); });
      replies.push_back(std::move(reply));
      return;
    }
    waiting_.remove_if([](const Request& request) {
      return std::ranges::all_of(request.replies, &Reply::IsCancelled);
    });
    auto queued = std::ranges::find(waiting_, url, &Request::url);
    if (queued == waiting_.end()) {
      queued = waiting_.insert(
          waiting_.end(), Request{url, mime, ++last_id_, {}, nullptr, {}, {}, 0});
    }
    queued->replies.push_back(std::move(reply));
    StartRequests();
  }

 private:
  struct Request {
    GURL url;
    std::string_view mime;
    size_t id;
    std::vector<Reply> replies;
    std::unique_ptr<network::SimpleURLLoader> loader;
    std::string bytes_to_decode;
    GURL blob_url;
    int decode_attempts = 0;
  };

  void StartRequests() {
    while (!waiting_.empty() && active_.size() < kMaxIconRequests) {
      Request request = std::move(waiting_.front());
      waiting_.pop_front();
      if (std::ranges::all_of(request.replies, &Reply::IsCancelled)) {
        continue;
      }
      const auto url = request.url;
      auto resource = std::make_unique<network::ResourceRequest>();
      resource->url = url;
      resource->credentials_mode = network::mojom::CredentialsMode::kOmit;
      resource->redirect_mode = network::mojom::RedirectMode::kError;
      request.loader = network::SimpleURLLoader::Create(std::move(resource), kAppIconTraffic);
      request.loader->SetTimeoutDuration(base::Seconds(10));
      request.loader->SetRetryOptions(
          1, network::SimpleURLLoader::RETRY_ON_NETWORK_CHANGE |
                 network::SimpleURLLoader::RETRY_ON_5XX);
      auto& download = active_.emplace(url, std::move(request)).first->second;
      download.loader->DownloadToString(
          profile_->GetDefaultStoragePartition()->GetURLLoaderFactoryForBrowserProcess().get(),
          base::BindOnce(&PhAppIconLoader::Downloaded, weak_.GetWeakPtr(), url),
          kMaxIconBytes);
    }
  }

  void Downloaded(const GURL& url, std::optional<std::string> bytes) {
    auto& request = active_.at(url);
    const auto* response = request.loader->ResponseInfo();
    const bool valid = bytes && !bytes->empty() && response && response->mime_type == request.mime;
    request.loader.reset();
    if (!valid) {
      Finish(url, request.id, {});
      return;
    }
    request.bytes_to_decode = std::move(*bytes);
    ++request.decode_attempts;
    if (!decoder_) {
      StartDecoder();
    }
    UpdateDecoderTimer();
    if (decoder_ready_) {
      DecodeBytes(request);
    }
  }

  void StartDecoder() {
    content::WebContents::CreateParams params(profile_);
    // The decoder has no browser view. Give its short-lived renderer normal
    // scheduling so Blink's image downloader can answer while the tab is idle.
    decoder_ = content::WebContents::Create(params);
    Observe(decoder_.get());
    // Blink installs the image downloader on the committed document.
    decoder_->GetController().LoadURL(GURL(url::kAboutBlankURL),
                                      content::Referrer(),
                                      ui::PAGE_TRANSITION_AUTO_TOPLEVEL, {});
  }

  void DocumentOnLoadCompletedInPrimaryMainFrame() override {
    if (decoder_ready_ ||
        decoder_->GetLastCommittedURL() != GURL(url::kAboutBlankURL)) {
      return;
    }
    decoder_ready_ = true;
    for (const auto& [url, request] : active_) {
      if (!request.bytes_to_decode.empty()) {
        DecodeBytes(request);
      }
    }
  }

  void PrimaryMainFrameRenderProcessGone(base::TerminationStatus) override {
    decoder_ready_ = false;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&PhAppIconLoader::RecoverDecoder,
                                   decoder_callbacks_.GetWeakPtr()));
  }

  void UpdateDecoderTimer() {
    if (!decoder_) {
      return;
    }
    const bool decoding = std::ranges::any_of(active_, [](const auto& entry) {
      return !entry.second.bytes_to_decode.empty();
    });
    if (decoding) {
      decoder_timer_.Start(FROM_HERE, kDecoderTimeout, this,
                           &PhAppIconLoader::RecoverDecoder);
    } else {
      decoder_timer_.Start(FROM_HERE, kDecoderIdleDelay, this,
                           &PhAppIconLoader::StopDecoder);
    }
  }

  void StopDecoder() {
    decoder_timer_.Stop();
    decoder_callbacks_.InvalidateWeakPtrs();
    Observe(nullptr);
    decoder_ready_ = false;
    decoder_.reset();
  }

  void RecoverDecoder() {
    // A disconnected downloader can leave several callbacks pending. Retain
    // the downloaded bytes and try them once in a fresh document.
    StopDecoder();
    std::vector<std::pair<GURL, size_t>> expired;
    bool retry = false;
    for (auto& [url, request] : active_) {
      if (request.bytes_to_decode.empty()) {
        continue;
      }
      request.blob_url = GURL();
      if (request.decode_attempts >= kMaxDecodeAttempts ||
          std::ranges::all_of(request.replies, &Reply::IsCancelled)) {
        expired.emplace_back(url, request.id);
      } else {
        ++request.decode_attempts;
        retry = true;
      }
    }
    if (retry) {
      StartDecoder();
    }
    for (const auto& [url, id] : expired) {
      Finish(url, id, {});
    }
    UpdateDecoderTimer();
  }

  void DecodeBytes(const Request& request) {
    // Both paths decode the downloaded bytes in Blink without navigating to
    // the CDN. Large files need a blob because Mojo limits the size of a URL.
    const auto encoded = base::Base64Encode(request.bytes_to_decode);
    const auto prefix = base::StrCat({"data:", request.mime, ";base64,"});
    if (prefix.size() + encoded.size() <= url::kMaxURLChars) {
      Decode(request.url, request.id, GURL(base::StrCat({prefix, encoded})));
      return;
    }
    decoder_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
        base::ASCIIToUTF16(base::StrCat({
            "URL.createObjectURL(new Blob([Uint8Array.fromBase64('", encoded,
            "')], {type:'", request.mime, "'}))"})),
        base::BindOnce(&PhAppIconLoader::BlobReady,
                       decoder_callbacks_.GetWeakPtr(), request.url, request.id),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
  }

  void BlobReady(const GURL& url, size_t id, base::Value result) {
    const auto* address = result.GetIfString();
    const GURL blob(address ? *address : "");
    auto found = active_.find(url);
    if (found == active_.end() || found->second.id != id) {
      RevokeBlob(blob);
      return;
    }
    if (!blob.SchemeIs(url::kBlobScheme)) {
      Finish(url, id, {});
      return;
    }
    found->second.blob_url = blob;
    Decode(url, id, blob);
  }

  void RevokeBlob(const GURL& blob) {
    if (blob.SchemeIs(url::kBlobScheme) && decoder_ &&
        decoder_->GetPrimaryMainFrame()->IsRenderFrameLive()) {
      decoder_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
          base::ASCIIToUTF16(base::StrCat({"URL.revokeObjectURL(",
                                         base::GetQuotedJSONString(blob.spec()), ")"})),
          base::NullCallback(), ISOLATED_WORLD_ID_CHROME_INTERNAL);
    }
  }

  void Decode(const GURL& url, size_t id, const GURL& image_url) {
    decoder_->DownloadImage(
        image_url, /*is_favicon=*/false, gfx::Size(kDecodedIconSize, kDecodedIconSize),
        kDecodedIconSize, /*bypass_cache=*/true,
        base::BindOnce(&PhAppIconLoader::Decoded,
                       decoder_callbacks_.GetWeakPtr(), url, id));
  }

  void Decoded(const GURL& url, size_t id, int, int, const GURL&,
               const std::vector<SkBitmap>& bitmaps, const std::vector<gfx::Size>&) {
    Finish(url, id, bitmaps.empty() || bitmaps.front().drawsNothing()
                        ? gfx::ImageSkia()
                        : gfx::ImageSkia::CreateFrom1xBitmap(bitmaps.front()));
  }

  void Finish(const GURL& url, size_t id, gfx::ImageSkia image) {
    const auto found = active_.find(url);
    if (found == active_.end() || found->second.id != id) {
      return;
    }
    RevokeBlob(found->second.blob_url);
    auto replies = std::move(found->second.replies);
    active_.erase(found);
    if (!image.isNull()) {
      cache_.Put(url, image);
      for (auto& reply : replies) {
        if (!reply.IsCancelled()) {
          std::move(reply).Run(image);
        }
      }
    }
    StartRequests();
    UpdateDecoderTimer();
  }

  const raw_ptr<Profile> profile_;
  std::list<Request> waiting_;
  std::map<GURL, Request> active_;
  base::LRUCache<GURL, gfx::ImageSkia> cache_{128};
  size_t last_id_ = 0;
  bool decoder_ready_ = false;
  base::OneShotTimer decoder_timer_;
  std::unique_ptr<content::WebContents> decoder_;
  base::WeakPtrFactory<PhAppIconLoader> decoder_callbacks_{this};
  base::WeakPtrFactory<PhAppIconLoader> weak_{this};
};

namespace {

constexpr int kMaxRailSlots = 5;
constexpr int kRailButtonSize = 38;
constexpr int kRailAppIconSize = 22;
constexpr int kRailSpacing = 4;
constexpr int kRailInset = 6;
// Match the ph.fr primary sidebar in light mode. The rail is brand chrome.
constexpr SkColor kRailBackground = SkColorSetRGB(0x12, 0x36, 0x2d);
constexpr SkColor kRailForeground = SkColorSetRGB(0xe0, 0xf5, 0xe9);
constexpr SkColor kRailSelection = SkColorSetRGB(0x33, 0x5e, 0x4f);
constexpr std::string_view kHomeEntry = "service:home";
constexpr std::string_view kProtectionEntry = "ph:protection";
bool IsBrowserPage(const GURL& url, std::string_view host) {
  return url.host() == host &&
         (url.SchemeIs(content::kChromeUIScheme) ||
          url.SchemeIs(content::kPhUIScheme));
}

bool IsHomePage(const GURL& url) {
  return IsBrowserPage(url, ph_activation::kHomeHost) ||
         IsBrowserPage(url, ph_activation::kHomeAliasHost);
}

constexpr size_t kCatalogBatchSize = 48;
constexpr int kCatalogCardHeight = 86;
constexpr int kCatalogCardGap = 12;
constexpr int kCatalogIconSize = 36;
constexpr int kSagittaCatalogIconSize = 44;

class CatalogSymbolButton : public views::MdTextButton {
  METADATA_HEADER(CatalogSymbolButton, views::MdTextButton)

 public:
  CatalogSymbolButton(PressedCallback callback,
                      std::u16string_view symbol,
                      int font_size_delta,
                      const std::u16string& description)
      : MdTextButton(std::move(callback), symbol) {
    SetStyle(ui::ButtonStyle::kText);
    SetCustomPadding(gfx::Insets());
    label()->SetFontList(label()->font_list().DeriveWithSizeDelta(font_size_delta));
    SetTooltipText(description);
    GetViewAccessibility().SetName(description);
  }
};

BEGIN_METADATA(CatalogSymbolButton)
END_METADATA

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

void StyleRailButton(views::MdTextButton* button) {
  button->SetStyle(ui::ButtonStyle::kText);
  button->SetCustomPadding(gfx::Insets());
  button->SetCornerRadius(8);
  button->SetEnabledTextColors(kRailForeground);
  button->SetBgColorOverrideDeprecated(SK_ColorTRANSPARENT);
  views::InkDrop::Get(button)->SetBaseColor(kRailForeground);
  views::InkDrop::Get(button)->SetHighlightOpacity(0.10f);
}

gfx::ImageSkia BuildHomeLogo() {
  const gfx::Image& resource = ui::ResourceBundle::GetSharedInstance()
                                   .GetImageNamed(IDR_PH_SIDEBAR_LOGO);
  if (resource.IsEmpty()) {
    return {};
  }
  const SkBitmap& logo = *resource.ToImageSkia()->bitmap();
  gfx::Rect bounds;
  size_t visible_pixels = 0;
  size_t dark_ink_pixels = 0;
  for (int y = 0; y < logo.height(); ++y) {
    for (int x = 0; x < logo.width(); ++x) {
      const SkColor pixel = logo.getColor(x, y);
      if (SkColorGetA(pixel) < 128) {
        continue;
      }
      bounds.Union(gfx::Rect(x, y, 1, 1));
      ++visible_pixels;
      const int red = SkColorGetR(pixel);
      const int green = SkColorGetG(pixel);
      const int blue = SkColorGetB(pixel);
      if (red < blue && blue < green && green < 128) {
        ++dark_ink_pixels;
      }
    }
  }
  SkBitmap cropped;
  const auto crop = SkIRect::MakeXYWH(bounds.x(), bounds.y(), bounds.width(),
                                    bounds.height());
  if (!logo.extractSubset(&cropped, crop)) {
    return {};
  }

  // The dark artwork uses dark green ink, a lime dot and a white counter.
  // Preserve the dot and antialiasing while opening the counter onto the rail.
  SkBitmap light;
  if (dark_ink_pixels > visible_pixels / 2 &&
      light.tryAllocN32Pixels(cropped.width(), cropped.height())) {
    for (int y = 0; y < cropped.height(); ++y) {
      for (int x = 0; x < cropped.width(); ++x) {
        const SkColor pixel = cropped.getColor(x, y);
        const auto red = SkColorGetR(pixel);
        const bool accent =
            SkColorGetG(pixel) > red && red > SkColorGetB(pixel);
        const auto opacity = (SkColorGetA(pixel) * (255 - red) + 127) / 255;
        *light.getAddr32(x, y) = SkPreMultiplyColor(
            accent ? pixel : SkColorSetA(SK_ColorWHITE, opacity));
      }
    }
    light.setImmutable();
    cropped = light;
  }

  const auto image = gfx::ImageSkia::CreateFrom1xBitmap(cropped);
  return gfx::ImageSkiaOperations::CreateResizedImage(
      image, skia::ImageOperations::RESIZE_BEST, FitIcon(image, 32));
}

ui::ImageModel HomeLogo() {
  static const base::NoDestructor<gfx::ImageSkia> logo{BuildHomeLogo()};
  return ui::ImageModel::FromImageSkia(*logo);
}

class EntryButton : public views::MdTextButton {
  METADATA_HEADER(EntryButton, views::MdTextButton)

 public:
  EntryButton(std::string key, std::u16string label,
              const base::DictValue* app, PressedCallback callback)
      : MdTextButton(std::move(callback),
                     key == kHomeEntry || key == kProtectionEntry
                         ? std::u16string()
                         : Initials(label)),
        key(std::move(key)) {
    SetTooltipText(label);
    GetViewAccessibility().SetName(label);
    GetViewAccessibility().SetRole(ax::mojom::Role::kTab);
    StyleRailButton(this);
    if (this->key == kHomeEntry) {
      SetImageModel(STATE_NORMAL, HomeLogo());
    } else if (this->key == kProtectionEntry) {
      SetAppearDisabledInInactiveWidget(false);
      SetImageModel(STATE_NORMAL, ui::ImageModel::FromVectorIcon(
                                      vector_icons::kShieldCheckIcon,
                                      kRailForeground, 26));
    }
    if (app) {
      sagitta_icon_ = this->key.starts_with("app:") && HasSagittaIcon(*app);
      for (const char* field : {"icon_filename", "icon_url"}) {
        if (const auto* value = app->FindString(field)) {
          icon_.Set(field, *value);
        }
      }
    }
  }

  void Select(bool selected) {
    SetBgColorOverrideDeprecated(selected ? kRailSelection : SK_ColorTRANSPARENT);
    GetViewAccessibility().SetIsSelected(selected);
  }

  void SetFavicon(const gfx::Image& favicon) {
    if (key != kHomeEntry && !has_catalog_icon_ && !favicon.IsEmpty()) {
      const auto icon = sagitta_icon_
          ? ui::ImageModel::FromImageSkia(
                CreateSagittaIcon(*favicon.ToImageSkia(), kRailAppIconSize))
          : ui::ImageModel::FromImage(favicon);
      SetImageModel(STATE_NORMAL, icon);
      SetText(u"");
    }
  }

  void LoadIcon(PhAppIconLoader* loader) {
    if (!loader || icon_.empty()) {
      return;
    }
    auto icon = std::move(icon_);
    icon_.clear();
    loader->Load(icon, base::BindOnce(&EntryButton::SetCatalogIcon, weak_.GetWeakPtr()));
  }

  const std::string key;

 private:
  void SetCatalogIcon(const gfx::ImageSkia& image) {
    has_catalog_icon_ = true;
    const auto icon = sagitta_icon_
        ? CreateSagittaIcon(image, kRailAppIconSize)
        : gfx::ImageSkiaOperations::CreateResizedImage(
              image, skia::ImageOperations::RESIZE_BEST,
              FitIcon(image, kRailAppIconSize));
    SetImageModel(STATE_NORMAL, ui::ImageModel::FromImageSkia(icon));
    SetText(u"");
  }

  static std::u16string Initials(const std::u16string& label) {
    auto initials = label.substr(0, 1);
    const auto space = label.find(u' ');
    if (space != std::u16string::npos && space + 1 < label.size()) {
      initials += label[space + 1];
    }
    return initials;
  }
  base::DictValue icon_;
  bool sagitta_icon_ = false;
  bool has_catalog_icon_ = false;
  base::WeakPtrFactory<EntryButton> weak_{this};
};

BEGIN_METADATA(EntryButton)
END_METADATA

class RailGroup : public views::View, public ui::SimpleMenuModel::Delegate {
  METADATA_HEADER(RailGroup, views::View)

 public:
  using OpenEntry = base::RepeatingCallback<void(std::string)>;

  RailGroup(bool apps, OpenEntry open, base::WeakPtr<PhAppIconLoader> icons = {})
      : prefix_(apps ? "app:" : "service:"), open_(std::move(open)), icons_(std::move(icons)) {
    overflow_ = AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&RailGroup::ShowOverflow, base::Unretained(this)),
        u"…"));
    StyleRailButton(overflow_);
    const char16_t* label = apps ? u"Autres applications ajoutées" : u"Autres applications de l’administration";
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
      auto key = prefix_ + *entry.FindString("id");
      if (key == kHomeEntry) {
        continue;
      }
      const auto& [entry_key, name] =
          entries_.emplace_back(std::move(key), Name(entry));
      if (buttons_.size() < kMaxRailSlots) {
        buttons_.push_back(AddChildView(std::make_unique<EntryButton>(
            entry_key, name, icons_ ? &entry : nullptr,
            base::BindRepeating(open_, entry_key))));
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
    selected_ = key;
    for (auto* button : buttons_) {
      button->Select(button->key == key);
    }
    UpdateOverflowSelection();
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

  void UpdateOverflowSelection() {
    const bool active = std::ranges::any_of(
        entries_ | std::views::drop(visible_entries()),
        [&](const auto& entry) { return entry.first == selected_; });
    overflow_->SetBgColorOverrideDeprecated(active ? kRailSelection
                                                   : SK_ColorTRANSPARENT);
  }

  void Layout(PassKey) override {
    int index = 0;
    for (auto* button : buttons_) {
      const bool visible = index < visible_entries();
      button->SetVisible(visible);
      if (visible && IsDrawn()) {
        button->LoadIcon(icons_.get());
      }
      button->SetBounds(0, index * (kRailButtonSize + kRailSpacing), width(),
                        kRailButtonSize);
      ++index;
    }
    overflow_->SetVisible(slots_ > visible_entries());
    UpdateOverflowSelection();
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
  const base::WeakPtr<PhAppIconLoader> icons_;
  raw_ptr<views::MdTextButton> overflow_ = nullptr;
  std::vector<std::pair<std::string, std::u16string>> entries_;
  std::vector<EntryButton*> buttons_;
  ui::SimpleMenuModel menu_{this};
  std::unique_ptr<views::MenuRunner> menu_runner_;
  int slots_ = 0;
  std::string selected_;
};

BEGIN_METADATA(RailGroup)
END_METADATA

class CatalogAppButton : public views::Button {
  METADATA_HEADER(CatalogAppButton, views::Button)

 public:
  CatalogAppButton(const std::u16string& name,
                   bool sagitta_icon,
                   PressedCallback callback)
      : Button(std::move(callback)), sagitta_icon_(sagitta_icon) {
    SetFocusBehavior(FocusBehavior::ALWAYS);
    SetTooltipText(name);
    GetViewAccessibility().SetName(name);
    views::InstallRoundRectHighlightPathGenerator(this, {}, kCornerRadius);
    UpdateBackground();

    SetUseDefaultFillLayout(true);
    auto* content = AddChildView(std::make_unique<views::View>());
    content->SetCanProcessEventsWithinSubtree(false);
    auto* layout = Stack(content, gfx::Insets(10), 6);
    layout->set_main_axis_alignment(views::BoxLayout::MainAxisAlignment::kCenter);
    layout->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);

    icon_ = content->AddChildView(std::make_unique<views::View>());
    icon_->SetLayoutManager(std::make_unique<views::FillLayout>());
    const int icon_size = sagitta_icon_ ? kSagittaCatalogIconSize
                                        : kCatalogIconSize;
    icon_->SetPreferredSize(gfx::Size(icon_size, icon_size));
    icon_->GetViewAccessibility().SetIsIgnored(true);
    auto* initial = icon_->AddChildView(std::make_unique<views::Label>(
        name.substr(0, 1), views::style::CONTEXT_DIALOG_TITLE));
    initial->GetViewAccessibility().SetIsIgnored(true);
    initial->SetBackground(views::CreateRoundedRectBackground(
        ui::kColorButtonBackgroundTonal, 8));
    auto* label = content->AddChildView(std::make_unique<views::Label>(name));
    label->GetViewAccessibility().SetIsIgnored(true);
  }

  void SetIcon(const gfx::ImageSkia& image) {
    icon_->RemoveAllChildViews();
    const auto icon = sagitta_icon_
                          ? CreateSagittaIcon(image, kSagittaCatalogIconSize)
                          : image;
    auto* view = icon_->AddChildView(std::make_unique<views::ImageView>(
        ui::ImageModel::FromImageSkia(icon)));
    if (!sagitta_icon_) {
      view->SetImageSize(FitIcon(image, kCatalogIconSize));
    }
    view->GetViewAccessibility().SetIsIgnored(true);
  }

 private:
  static constexpr int kCornerRadius = 10;

  ui::Cursor GetCursor(const ui::MouseEvent& event) override {
    return GetEnabled() ? ui::Cursor(ui::mojom::CursorType::kHand)
                        : Button::GetCursor(event);
  }

  void StateChanged(ButtonState old_state) override {
    Button::StateChanged(old_state);
    UpdateBackground();
  }

  void UpdateBackground() {
    const auto color = GetState() == STATE_HOVERED || GetState() == STATE_PRESSED
                           ? ui::kColorButtonBackgroundPressed
                           : ui::kColorButtonBackground;
    SetBackground(views::CreateRoundedRectBackground(color, kCornerRadius));
  }

  const bool sagitta_icon_;
  raw_ptr<views::View> icon_ = nullptr;
};

BEGIN_METADATA(CatalogAppButton)
END_METADATA

class CatalogTile : public views::View {
  METADATA_HEADER(CatalogTile, views::View)

 public:
  CatalogTile(std::string id,
              const std::u16string& name,
              bool sagitta_icon,
              views::Button::PressedCallback open)
      : id_(std::move(id)) {
    app_ = AddChildView(
        std::make_unique<CatalogAppButton>(name, sagitta_icon, std::move(open)));
  }

  void SetRemoveAction(base::RepeatingClosure remove) {
    if (static_cast<bool>(remove) == (remove_ != nullptr)) {
      return;
    }
    if (!remove) {
      if (remove_->HasFocus()) {
        app_->RequestFocus();
      }
      auto* old_button = remove_.get();
      remove_ = nullptr;
      RemoveChildViewT(old_button);
      return;
    }
    remove_ = AddChildView(std::make_unique<CatalogSymbolButton>(
        std::move(remove), u"×", 8,
        base::StrCat({u"Retirer ", app_->GetTooltipText(),
                      u" de la barre latérale"})));
  }

  const std::string& id() const { return id_; }
  CatalogAppButton* app() const { return app_; }

 private:
  void Layout(PassKey) override {
    app_->SetBoundsRect(GetContentsBounds());
    if (remove_) {
      constexpr int kSize = 32;
      constexpr int kInset = 4;
      remove_->SetBounds(std::max(kInset, width() - kSize - kInset), kInset,
                         kSize, kSize);
    }
    LayoutSuperclass<views::View>(this);
  }

  const std::string id_;
  raw_ptr<CatalogAppButton> app_ = nullptr;
  raw_ptr<views::MdTextButton> remove_ = nullptr;
};

BEGIN_METADATA(CatalogTile)
END_METADATA

class CatalogGridLayout : public views::LayoutManagerBase {
 private:
  views::ProposedLayout CalculateProposedLayout(
      const views::SizeBounds& available) const override {
    constexpr int kCardWidth = 144;
    constexpr int kRowStep = kCatalogCardHeight + kCatalogCardGap;
    const int width =
        available.width().value_or(5 * kCardWidth + 4 * kCatalogCardGap);
    const int columns = std::max(
        1, (width + kCatalogCardGap) / (kCardWidth + kCatalogCardGap));
    const int card_width =
        std::max(0, (width - (columns - 1) * kCatalogCardGap) / columns);
    views::ProposedLayout layout;
    int index = 0;
    for (const auto& child : host_view()->children()) {
      layout.child_layouts.emplace_back(
          child.get(), true,
          gfx::Rect((index % columns) * (card_width + kCatalogCardGap),
                    (index / columns) * kRowStep, card_width,
                    kCatalogCardHeight));
      ++index;
    }
    const int rows = (index + columns - 1) / columns;
    layout.host_size =
        gfx::Size(width, std::max(0, rows * kRowStep - kCatalogCardGap));
    return layout;
  }
};

struct CatalogFilter {
  enum class Group { kAll, kCategory, kLegacyCategory, kCollection };

  Group group = Group::kAll;
  std::string id;

  bool operator==(const CatalogFilter&) const = default;
};

class AppCatalog : public views::View,
                   public views::TextfieldController {
  METADATA_HEADER(AppCatalog, views::View)

 public:
  using OpenApp = base::RepeatingCallback<void(std::string)>;

  AppCatalog(OpenApp open_app, base::RepeatingClosure close,
             base::WeakPtr<PhAppIconLoader> icons)
      : open_app_(std::move(open_app)), close_(std::move(close)), icons_(std::move(icons)) {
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
    auto* dismiss = header->AddChildView(std::make_unique<CatalogSymbolButton>(
        close_, u"×", 8, u"Fermer le catalogue"));
    dismiss->SetPreferredSize(gfx::Size(36, 36));
    AddChildView(std::make_unique<views::Separator>());

    auto* body = AddChildView(std::make_unique<views::View>());
    layout->SetFlexForView(body, 1);
    auto* columns = body->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 24));
    auto* category_scroll = body->AddChildView(std::make_unique<views::ScrollView>());
    category_scroll->SetPreferredSize(gfx::Size(196, 0));
    category_scroll->SetHorizontalScrollBarMode(views::ScrollView::ScrollBarMode::kDisabled);
    category_scroll->ClipHeightTo(0, 0);
    categories_ = category_scroll->SetContents(std::make_unique<views::View>());
    Stack(categories_, {}, 4);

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
    SetFilters();

    status_ = main->AddChildView(std::make_unique<views::Label>());
    status_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    retry_ = main->AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AppCatalog::Load, weak_.GetWeakPtr()), u"Réessayer"));
    retry_->SetVisible(false);

    result_scroll_ = main->AddChildView(std::make_unique<views::ScrollView>());
    result_scroll_->SetHorizontalScrollBarMode(views::ScrollView::ScrollBarMode::kDisabled);
    result_scroll_->ClipHeightTo(0, 0);
    main_layout->SetFlexForView(result_scroll_, 1);
    results_ = result_scroll_->SetContents(std::make_unique<views::View>());
    results_->SetLayoutManager(std::make_unique<CatalogGridLayout>());
    on_results_scrolled_ =
        result_scroll_->AddContentsScrolledCallback(base::BindRepeating(
            &AppCatalog::MaybeScheduleMoreResults, weak_.GetWeakPtr()));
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

  void CancelIcons() { icon_requests_.InvalidateWeakPtrs(); }

  bool AcceleratorPressed(const ui::Accelerator&) override {
    close_.Run();
    return true;
  }

  void ContentsChanged(views::Textfield*, const std::u16string&) override {
    ResetResults();
  }

 private:
  void Layout(PassKey) override {
    LayoutSuperclass<views::View>(this);
    MaybeScheduleMoreResults();
  }

  void Loaded(std::optional<base::DictValue> data) {
    if (!data) {
      Failed(base::BindRepeating(&AppCatalog::Load, weak_.GetWeakPtr()));
      return;
    }
    data_ = std::move(*data);
    SetFilters();
    ResetResults();
  }

  CatalogFilter CategoryOf(const base::DictValue& app) const {
    if (const auto* id = app.FindString("category_id")) {
      return {CatalogFilter::Group::kCategory, *id};
    }
    const auto& label = *app.FindString("category");
    const auto known = category_ids_.find(label);
    if (known != category_ids_.end()) {
      return {CatalogFilter::Group::kCategory, known->second};
    }
    return {CatalogFilter::Group::kLegacyCategory, label};
  }

  void SetFilters() {
    buttons_.clear();
    category_ids_.clear();
    categories_->RemoveAllChildViews();
    AddFilter({}, u"Toutes les applications");

    using Group = CatalogFilter::Group;
    if (const auto* terms = data_.FindList("collections"); terms && !terms->empty()) {
      AddHeading(u"Collections");
      for (const auto& value : *terms) {
        const auto& term = value.GetDict();
        AddFilter({Group::kCollection, *term.FindString("id")}, Name(term));
      }
      auto* separator = categories_->AddChildView(std::make_unique<views::Separator>());
      separator->GetViewAccessibility().SetIsIgnored(true);
    }

    AddHeading(u"Catégories");
    if (const auto* terms = data_.FindList("categories")) {
      // The server returns categories in display order.
      for (const auto& value : *terms) {
        const auto& term = value.GetDict();
        const auto& id = *term.FindString("id");
        category_ids_.emplace(*term.FindString("name"), id);
        AddFilter({Group::kCategory, id}, Name(term));
      }
    }
    std::map<std::u16string, CatalogFilter> legacy_categories;
    for (const auto& value : Entries(data_, true)) {
      auto category = CategoryOf(value.GetDict());
      if (category.group == Group::kLegacyCategory) {
        auto label = base::UTF8ToUTF16(category.id);
        legacy_categories.try_emplace(std::move(label), std::move(category));
      }
    }
    for (const auto& [label, filter] : legacy_categories) {
      AddFilter(filter, label);
    }

    if (std::ranges::none_of(buttons_, [&](const auto& option) { return option.first == filter_; })) {
      filter_ = {};
    }
    UpdateFilters();
  }

  void AddHeading(const std::u16string& text) {
    auto* heading = categories_->AddChildView(std::make_unique<views::Label>(
        text, views::style::CONTEXT_LABEL, views::style::STYLE_PRIMARY));
    heading->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    heading->GetViewAccessibility().SetRole(ax::mojom::Role::kHeading);
  }

  void AddFilter(CatalogFilter filter, const std::u16string& label) {
    auto* button = categories_->AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AppCatalog::Filter, weak_.GetWeakPtr(), filter),
        label));
    button->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    button->SetTooltipText(label);
    button->GetViewAccessibility().SetRole(ax::mojom::Role::kRadioButton);
    buttons_.emplace_back(std::move(filter), button);
  }

  void UpdateFilters() {
    for (const auto& [filter, button] : buttons_) {
      const bool selected = filter == filter_;
      button->SetStyle(selected ? ui::ButtonStyle::kTonal : ui::ButtonStyle::kText);
      button->GetViewAccessibility().SetCheckedState(
          selected ? ax::mojom::CheckedState::kTrue : ax::mojom::CheckedState::kFalse);
    }
  }

  void Filter(CatalogFilter filter) {
    filter_ = std::move(filter);
    UpdateFilters();
    ResetResults();
  }

  bool Matches(const base::DictValue& app) const {
    switch (filter_.group) {
      case CatalogFilter::Group::kAll:
        return true;
      case CatalogFilter::Group::kCategory:
      case CatalogFilter::Group::kLegacyCategory:
        return CategoryOf(app) == filter_;
      case CatalogFilter::Group::kCollection:
        const auto* id = app.FindString("collection_id");
        return id && *id == filter_.id;
    }
  }

  void Failed(base::RepeatingClosure retry) {
    status_->SetText(u"Connexion à ph.fr indisponible.");
    status_->SetVisible(true);
    retry_->SetCallback(std::move(retry));
    retry_->SetVisible(true);
  }

  void ResetResults() {
    if (!results_) {
      return;
    }
    CancelIcons();
    matches_.clear();
    result_scroll_->ScrollToOffset(gfx::PointF());
    results_->RemoveAllChildViews();
    const std::u16string search(search_->GetText());
    const auto& apps = Entries(data_, true);
    for (size_t i = 0; i < apps.size(); ++i) {
      const auto& app = apps[i].GetDict();
      if (Matches(app) &&
          (search.empty() || base::i18n::StringSearchIgnoringCaseAndAccents(
                                 search, Name(app), nullptr, nullptr))) {
        matches_.push_back(i);
      }
    }
    AppendResults();
    UpdateResultsStatus();
  }

  bool IsNearEndOfResults() const {
    if (!results_ || !IsDrawn() ||
        results_->children().size() >= matches_.size()) {
      return false;
    }
    const gfx::Rect visible = result_scroll_->GetVisibleRect();
    return !visible.IsEmpty() &&
           results_->height() - visible.bottom() <=
               2 * (kCatalogCardHeight + kCatalogCardGap);
  }

  void MaybeScheduleMoreResults() {
    if (append_scheduled_ || !IsNearEndOfResults()) {
      return;
    }
    append_scheduled_ = true;
    // Let ScrollView finish updating its viewport before adding children.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&AppCatalog::AppendIfNearEnd,
                                  weak_.GetWeakPtr()));
  }

  void AppendIfNearEnd() {
    append_scheduled_ = false;
    if (IsNearEndOfResults()) {
      AppendResults();
    }
  }

  base::RepeatingClosure RemoveAction(const std::string& id) {
    return base::BindRepeating(&AppCatalog::Change, weak_.GetWeakPtr(), id,
                               false);
  }

  void AppendResults() {
    const auto* service = ph_activation::ActivationService::Get();
    if (!service || !service->HasSidebar()) {
      return;
    }
    const auto& apps = Entries(data_, true);
    const size_t start = results_->children().size();
    const size_t end = std::min(start + kCatalogBatchSize, matches_.size());
    for (size_t i = start; i < end; ++i) {
      const auto& app = apps[matches_[i]].GetDict();
      const auto& id = *app.FindString("id");
      auto* tile = results_->AddChildView(std::make_unique<CatalogTile>(
          id, Name(app), HasSagittaIcon(app),
          base::BindRepeating(&AppCatalog::OpenTile, weak_.GetWeakPtr(), id)));
      if (FindEntry(service->sidebar(), "app:" + id)) {
        tile->SetRemoveAction(RemoveAction(id));
      }
      tile->SetEnabled(!pending_);
      if (icons_ && parent()->GetVisible()) {
        icons_->Load(app, base::BindOnce(&AppCatalog::SetTileIcon,
                                        icon_requests_.GetWeakPtr(), tile->app()));
      }
    }
  }

  void UpdateResultsStatus() {
    if (!pending_ && !retry_->GetVisible() && !data_.empty()) {
      status_->SetText(matches_.empty() ? u"Aucun résultat" : u"");
    }
    status_->SetVisible(!status_->GetText().empty());
  }

  void SetTileIcon(CatalogAppButton* tile, const gfx::ImageSkia& image) {
    tile->SetIcon(image);
  }

  void OpenTile(std::string id) {
    auto* service = ph_activation::ActivationService::Get();
    if (pending_ || !service || !service->HasSidebar()) {
      return;
    }
    auto key = "app:" + id;
    if (!FindEntry(service->sidebar(), key)) {
      Change(std::move(id), true);
      return;
    }
    close_.Run();
    open_app_.Run(std::move(key));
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
      row->SetEnabled(false);
    }
    service->UpdateSidebarApp(
        id, add, base::BindOnce(&AppCatalog::Changed, weak_.GetWeakPtr(), id, add));
  }

  void Changed(std::string id, bool add, std::optional<base::DictValue> state) {
    pending_ = false;
    if (!state) {
      Failed(base::BindRepeating(&AppCatalog::Change, weak_.GetWeakPtr(), id, add));
    }
    // Let the pressed button finish processing its event before removing it.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&AppCatalog::FinishChange, weak_.GetWeakPtr(), id, add,
                       state.has_value()));
    if (state && add && IsDrawn()) {
      close_.Run();
      open_app_.Run("app:" + id);
    }
  }

  void FinishChange(const std::string& id, bool add, bool updated) {
    for (const auto& child : results_->children()) {
      auto* tile = static_cast<CatalogTile*>(child.get());
      tile->SetEnabled(!pending_);
      if (updated && tile->id() == id) {
        tile->SetRemoveAction(add ? RemoveAction(id) : base::RepeatingClosure());
      }
    }
    UpdateResultsStatus();
  }

  const OpenApp open_app_;
  const base::RepeatingClosure close_;
  const base::WeakPtr<PhAppIconLoader> icons_;
  base::DictValue data_;
  CatalogFilter filter_;
  std::map<std::string, std::string> category_ids_;
  std::vector<std::pair<CatalogFilter, raw_ptr<views::MdTextButton>>> buttons_;
  raw_ptr<views::Textfield> search_ = nullptr;
  raw_ptr<views::View> categories_ = nullptr;
  raw_ptr<views::Label> status_ = nullptr;
  raw_ptr<views::MdTextButton> retry_ = nullptr;
  raw_ptr<views::ScrollView> result_scroll_ = nullptr;
  raw_ptr<views::View> results_ = nullptr;
  std::vector<size_t> matches_;
  base::CallbackListSubscription on_results_scrolled_;
  bool append_scheduled_ = false;
  bool pending_ = false;
  base::WeakPtrFactory<AppCatalog> icon_requests_{this};
  base::WeakPtrFactory<AppCatalog> weak_{this};
};

BEGIN_METADATA(AppCatalog)
END_METADATA

}  // namespace

PhSidebarView::PhSidebarView(BrowserView* browser_view,
                             views::View* catalog,
                             base::RepeatingCallback<void(bool)> dim_tab_strips)
    : browser_view_(browser_view),
      catalog_(catalog),
      dim_tab_strips_(std::move(dim_tab_strips)),
      icons_(std::make_unique<PhAppIconLoader>(browser_view->browser()->GetProfile())) {
  SetVisible(false);
  SetPreferredSize(gfx::Size(kWidth, 0));
  SetBackground(views::CreateSolidBackground(kRailBackground));
  GetViewAccessibility().SetName(u"Services et applications");
  const auto open = base::BindRepeating(&PhSidebarView::Open, weak_.GetWeakPtr());
  home_ = AddChildView(std::make_unique<EntryButton>(
      std::string(kHomeEntry), u"Accueil ph.fr", nullptr,
      base::BindRepeating(open, std::string(kHomeEntry))));
  protection_ = AddChildView(std::make_unique<EntryButton>(
      std::string(kProtectionEntry), u"Protection", nullptr,
      base::BindRepeating(open, std::string(kProtectionEntry))));
  services_ = AddChildView(std::make_unique<RailGroup>(false, open, icons_->GetWeakPtr()));
  apps_ = AddChildView(std::make_unique<RailGroup>(true, open, icons_->GetWeakPtr()));
  auto* button = AddChildView(std::make_unique<CatalogSymbolButton>(
      base::BindRepeating(&PhSidebarView::ShowCatalog, weak_.GetWeakPtr()),
      u"+", 10, u"Ajouter une application"));
  StyleRailButton(button);
  add_ = button;

  browser_view_->browser()->GetTabStripModel()->AddObserver(this);
  if (auto* service = ph_activation::ActivationService::Get()) {
    observation_ = service->Observe(
        base::BindRepeating(&PhSidebarView::Update, weak_.GetWeakPtr()));
  }
  Update();
}

PhSidebarView::~PhSidebarView() = default;

void PhSidebarView::Layout(PassKey) {
  auto* services = static_cast<RailGroup*>(services_.get());
  auto* apps = static_cast<RailGroup*>(apps_.get());
  constexpr int step = kRailButtonSize + kRailSpacing;
  const int button_width = std::max(0, width() - 2 * kRailInset);
  const int groups_top = kRailInset + 2 * step;
  const int add_y = std::max(0, height() - kRailInset - kRailButtonSize);
  const int groups_bottom = add_->GetVisible() ? add_y : height();
  const int available = std::max(0, groups_bottom - groups_top) / step;
  int upper = std::min(services->wanted_slots(), (available + 1) / 2);
  const int lower = std::min(apps->wanted_slots(), available - upper);
  upper = std::min(services->wanted_slots(), available - lower);
  const auto group_height = [](int slots) {
    return slots > 0 ? slots * step - kRailSpacing : 0;
  };
  home_->SetBounds(kRailInset, kRailInset, button_width, kRailButtonSize);
  protection_->SetBounds(kRailInset, kRailInset + step, button_width,
                         kRailButtonSize);
  services->SetSlots(upper);
  services->SetBounds(kRailInset, groups_top, button_width, group_height(upper));
  apps->SetSlots(lower);
  apps->SetBounds(kRailInset, add_y - kRailSpacing - group_height(lower),
                  button_width, group_height(lower));
  add_->SetBounds(kRailInset, add_y, button_width, kRailButtonSize);
  LayoutSuperclass<views::AccessiblePaneView>(this);
}

void PhSidebarView::Update() {
  auto* service = ph_activation::ActivationService::Get();
  const bool active = service && service->HasSidebar();
  const bool visible = service && browser_view_->GetIsNormalType();
  add_->SetVisible(active);
  if (visible != GetVisible()) {
    SetVisible(visible);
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
  if (!active || pharmacy_changed) {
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
  auto* contents =
      browser_view_->browser()->GetTabStripModel()->GetActiveWebContents();
  const auto* active = PhSidebarTab::From(contents);
  const auto key = active ? std::string_view(active->entry) : std::string_view();
  const auto* activation = ph_activation::ActivationService::Get();
  const GURL url = contents ? contents->GetVisibleURL() : GURL();
  const bool home = IsHomePage(url);
  const bool protection = (IsBrowserPage(url, "settings") &&
                           url.path() == "/privacy") ||
      (activation && (url.path() == "/securite" ||
                      url.path().starts_with("/securite/")) &&
       url::Origin::Create(activation->GetHomeOrigin()).IsSameOriginWith(url));
  static_cast<EntryButton*>(home_.get())->Select(home);
  static_cast<EntryButton*>(protection_.get())->Select(protection);
  for (auto* list : {services_.get(), apps_.get()}) {
    static_cast<RailGroup*>(list)->Select(key);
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
  if (contents == browser_view_->browser()->GetTabStripModel()->GetActiveWebContents()) {
    UpdateSelection();
  }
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
    if (tag && tag->entry != kHomeEntry && tag->entry != kProtectionEntry &&
        (!pharmacy || tag->pharmacy != *pharmacy ||
         !FindEntry(sidebar_, tag->entry))) {
      model->CloseWebContentsAt(i, TabCloseTypes::CLOSE_NONE);
    }
  }
}

void PhSidebarView::Open(std::string entry) {
  const bool home = entry == kHomeEntry;
  const bool protection = entry == kProtectionEntry;
  const bool builtin = home || protection;
  const auto* row = builtin ? nullptr : FindEntry(sidebar_, entry);
  const auto* pharmacy = sidebar_.FindString("pharmacy_id");
  if (!builtin && (!row || !pharmacy)) {
    return;
  }
  GURL url;
  if (home) {
    url = GURL(ph_activation::kHomeUrl);
  } else if (protection) {
    const auto* activation = ph_activation::ActivationService::Get();
    url = activation && activation->HasSidebar()
              ? activation->GetHomeOrigin().Resolve(
                    pharmacy ? "/securite?contexte=pharmacy%3A" + *pharmacy
                             : "/securite")
              : GURL("chrome://settings/privacy");
  } else {
    url = GURL(*row->FindString("url"));
  }
  if (!url.is_valid()) {
    return;
  }
  auto* browser = browser_view_->browser();
  auto* model = browser->GetTabStripModel();
  for (int i = 0; i < model->count(); ++i) {
    auto* contents = model->GetWebContentsAt(i);
    const auto* tag = PhSidebarTab::From(contents);
    const auto& visible = contents->GetVisibleURL();
    if ((home && IsHomePage(visible)) ||
        (protection && visible == url)) {
      model->ActivateTabAt(i);
      return;
    }
    if (!builtin && tag && tag->entry == entry && tag->pharmacy == *pharmacy) {
      model->ActivateTabAt(i);
      return;
    }
  }
  auto* profile = browser->GetProfile();
  auto site_instance = builtin
      ? content::SiteInstance::CreateForURL(profile, url)
      : content::SiteInstance::CreateForFixedStoragePartition(
            profile, url, content::StoragePartitionConfig::Create(
                profile, "phsidebar", *pharmacy + "-" + entry, false));
  auto contents = content::WebContents::Create(
      content::WebContents::CreateParams(profile, site_instance));
  auto* page = contents.get();
  if (!protection) {
    PhSidebarTab::Mark(page, std::move(entry), builtin ? "" : *pharmacy);
  }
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
      base::BindRepeating(&PhSidebarView::CloseCatalog, weak_.GetWeakPtr()),
      icons_->GetWeakPtr()));
  catalog_->SetVisible(true);
  browser_view_->InvalidateLayout();
  page->search()->RequestFocus();
  page->Load();
}

void PhSidebarView::CloseCatalog() {
  if (catalog_->GetVisible()) {
    static_cast<AppCatalog*>(catalog_->children().front().get())->CancelIcons();
    catalog_->SetVisible(false);
    browser_view_->InvalidateLayout();
    add_->RequestFocus();
  }
}

BEGIN_METADATA(PhSidebarView)
END_METADATA
