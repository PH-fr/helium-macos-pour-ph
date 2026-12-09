// ph Browser customization.
#include "components/ph_activation/configuration.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

#include "base/base64url.h"
#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "base/version.h"
#include "crypto/keypair.h"
#include "crypto/sha2.h"
#include "crypto/sign.h"
#include "url/gurl.h"

namespace ph_activation {
namespace {

constexpr char kRootId[] = "ph-configuration-root";
constexpr char kManifestType[] = "ph-configuration-keys+jws";
constexpr char kConfigurationType[] = "ph-configuration+jws";

std::string_view Text(const base::DictValue& dict, std::string_view name) {
  const auto* value = dict.FindString(name);
  return value ? std::string_view(*value) : std::string_view();
}

bool Plain(std::string_view text, size_t max) {
  return !text.empty() && text.size() <= max &&
         std::ranges::none_of(text, [](unsigned char c) {
           return c == '<' || c == '>' || c == 127 ||
                  (c < 32 && c != '\n' && c != '\r' && c != '\t');
         });
}

bool Identifier(std::string_view value, size_t maximum = 64) {
  return !value.empty() && value.size() <= maximum &&
         std::ranges::all_of(value, [](char c) {
           return base::IsAsciiAlphaNumeric(c) || c == '-' || c == '_';
         });
}

bool Uuid(std::string_view value) {
  return base::Uuid::ParseLowercase(value).is_valid();
}

bool NullOrPlain(const base::DictValue& dict, std::string_view name,
                 size_t maximum) {
  const auto* value = dict.Find(name);
  return value && (value->is_none() ||
                   (value->is_string() && Plain(value->GetString(), maximum)));
}

bool SafeLink(const base::DictValue& dict, bool nullable) {
  const auto* value = dict.Find("url");
  if (!value) {
    return false;
  }
  if (nullable && value->is_none()) {
    return true;
  }
  const auto* spec = value->GetIfString();
  if (!spec || spec->size() > 512) {
    return false;
  }
  const GURL url(*spec);
  return url.is_valid() && url.SchemeIs("https") && url.has_host() &&
         !url.has_username() && !url.has_password() &&
         std::ranges::none_of(*spec, [](unsigned char c) {
           return c <= 32 || c == 127 || c == '\\' || c == '<' || c == '>';
         });
}

bool ValidDate(const base::DictValue& dict, std::string_view field,
               bool nullable) {
  const auto* value = dict.Find(field);
  if (!value) {
    return false;
  }
  if (nullable && value->is_none()) {
    return true;
  }
  base::Time parsed;
  const auto* text = value->GetIfString();
  return text && text->size() <= 35 && text->ends_with('Z') &&
         base::Time::FromUTCString(text->c_str(), &parsed);
}

bool Organization(const base::DictValue& dict) {
  const auto id = Text(dict, "id");
  return dict.size() == 2 && !id.empty() && id.size() <= 20 &&
         std::ranges::all_of(id, [](char c) { return base::IsAsciiDigit(c); }) &&
         Plain(Text(dict, "name"), 512);
}

bool HexColor(std::string_view color) {
  return color.size() == 7 && color[0] == '#' &&
         std::ranges::all_of(color.substr(1), base::IsHexDigit<char>);
}

bool Links(const base::ListValue& links, bool complete) {
  std::set<std::string_view> ids;
  return links.size() <= 160 && std::ranges::all_of(links, [&](const auto& value) {
    const auto* link = value.GetIfDict();
    if (!link || link->size() != (complete ? 6u : 4u)) {
      return false;
    }
    const auto id = Text(*link, "id");
    return Identifier(id) && ids.insert(id).second &&
           Plain(Text(*link, "name"), 400) && SafeLink(*link, false) &&
           NullOrPlain(*link, "description", 2048) &&
           (!complete || (Identifier(Text(*link, "icon")) &&
                          (HexColor(Text(*link, "color")) ||
                           (link->Find("color") && link->Find("color")->is_none()))));
  });
}

bool CompleteItem(const base::DictValue& item, std::string_view type) {
  constexpr std::string_view kTypes[] = {
      "shortcut-list", "security", "ghostery", "versions", "ph-home",
      "password-vault", "shortcuts", "group-apps", "group-news",
      "pharmacy-news", "announcement", "agenda", "clock", "weather", "news",
      "pharmacy-stats", "support", "notes", "tasks", "weather-ephemeris",
      "access", "day", "office", "professional-watch", "protection", "today",
      "domains"};
  const auto* settings = item.FindDict("settings");
  const auto* links = item.FindList("links");
  if (item.size() != 10 || !Identifier(Text(item, "icon")) ||
      !std::ranges::contains(kTypes, type) || !settings || !links ||
      !Links(*links, true) || (type != "shortcut-list" && !links->empty())) {
    return false;
  }
  return std::ranges::all_of(*settings, [type](const auto& entry) {
    const auto [key, value] = entry;
    const auto* text = value.GetIfString();
    if (!text) {
      return false;
    }
    if (type == "clock" && key == "timezone") {
      return Plain(*text, 80);
    }
    const bool weather =
        type == "weather" || type == "today" || type == "weather-ephemeris";
    if (weather && key == "city") {
      return Plain(*text, 280);
    }
    return weather && key == "communeCode" && text->size() == 5 &&
           Identifier(*text);
  });
}

bool Items(const base::ListValue& items,
           std::set<std::string_view>& widget_ids, bool complete) {
  return items.size() <= (complete ? 2000u : 120u) &&
         std::ranges::all_of(items, [&](const auto& value) {
           const auto* item = value.GetIfDict();
           if (!item) {
             return false;
           }
           const auto id = Text(*item, "id");
           const auto type = Text(*item, "type");
           const auto mode = Text(*item, "mode");
           const auto size = item->FindInt("size").value_or(0);
           const auto height = item->FindInt("height").value_or(0);
           if (!Identifier(id) || !widget_ids.insert(id).second ||
               !Plain(Text(*item, "title"), 240) || size < 1 || size > 3 ||
               height < 1 || height > 2 ||
               !Plain(Text(*item, "origin"), 64) ||
               (mode != "optional" && mode != "mandatory" && mode != "fixed")) {
             return false;
           }
           if (complete) {
             return CompleteItem(*item, type);
           }
           if (type == "shortcuts") {
             const auto* links = item->FindList("links");
             return item->size() == 8 && links && Links(*links, false);
           }
           return item->size() == 7 &&
                  (type == "news" || type == "announcement");
         });
}

bool Dashboard(const base::DictValue& dict) {
  const auto* theme = dict.FindDict("theme");
  const auto* pages = dict.FindList("pages");
  const auto* announcements = dict.FindList("announcements");
  const auto* sources = dict.FindDict("sources");
  const base::Version minimum(Text(dict, "min_portal"));
  const int schema = dict.FindInt("schema_version").value_or(0);
  const bool complete = schema == 2;
  if (dict.size() != 6 || (schema != 1 && !complete) || !theme ||
      !pages || pages->size() > (complete ? 528u : 64u) || !announcements ||
      announcements->size() > 100 || !sources || sources->size() > (complete ? 66u : 64u) ||
      !minimum.IsValid() || minimum > base::Version(complete ? "2.0.0" : "1.0.0")) {
    return false;
  }
  const auto accent = Text(*theme, "accent");
  if (!theme->empty() && (theme->size() != 1 || !HexColor(accent))) {
    return false;
  }
  for (const auto [scope, value] : *sources) {
    if (!Plain(scope, 64) || !value.is_string() || !Uuid(value.GetString())) {
      return false;
    }
  }
  std::set<std::string_view> page_ids;
  std::set<std::string_view> widget_ids;
  for (const auto& value : *pages) {
    const auto* page = value.GetIfDict();
    if (!page || page->size() != 3) {
      return false;
    }
    const auto id = Text(*page, "id");
    const auto* items = page->FindList("items");
    if (!Identifier(id) || !page_ids.insert(id).second ||
        !Plain(Text(*page, "title"), 240) || !items ||
        !Items(*items, widget_ids, complete)) {
      return false;
    }
  }
  std::set<std::string_view> notices;
  return std::ranges::all_of(*announcements, [&](const auto& value) {
    const auto* notice = value.GetIfDict();
    if (!notice) {
      return false;
    }
    const bool has_revision = complete && notice->contains("revision");
    if (notice->size() != (complete ? 10u : 8u) + (has_revision ? 1u : 0u) ||
        (has_revision && notice->FindInt("revision").value_or(0) < 1)) {
      return false;
    }
    if (complete) {
      const auto* image = notice->Find("image");
      if (!Plain(Text(*notice, "issuer_scope"), 64) || !image ||
          (!image->is_none() &&
           (!image->is_string() || image->GetString().size() > 512 ||
            !GURL(image->GetString()).SchemeIs("https")))) {
        return false;
      }
    }
    const auto id = Text(*notice, "id");
    const auto importance = Text(*notice, "importance");
    return Uuid(id) && notices.insert(id).second &&
           Plain(Text(*notice, "title"), 400) &&
           Plain(Text(*notice, "body"), 12000) &&
           Plain(Text(*notice, "issuer"), 512) && SafeLink(*notice, true) &&
           (importance == "normal" || importance == "important" ||
            importance == "critical") &&
           ValidDate(*notice, "starts_at", false) &&
           ValidDate(*notice, "ends_at", true);
  });
}

std::optional<std::vector<uint8_t>> Decode(std::string_view encoded) {
  auto bytes = base::Base64UrlDecode(encoded,
                                     base::Base64UrlDecodePolicy::DISALLOW_PADDING);
  if (!bytes) {
    return std::nullopt;
  }
  std::string canonical;
  base::Base64UrlEncode(*bytes, base::Base64UrlEncodePolicy::OMIT_PADDING,
                        &canonical);
  return canonical == encoded ? std::move(bytes) : std::nullopt;
}

std::optional<base::DictValue> ReadJson(std::string_view encoded) {
  auto bytes = Decode(encoded);
  return bytes ? base::JSONReader::ReadDict(base::as_string_view(*bytes),
                                             base::JSON_PARSE_RFC, 16)
               : std::nullopt;
}

struct Jws {
  std::string_view signing_input;
  std::string_view payload;
  std::string kid;
  std::vector<uint8_t> signature;

  bool Verify(std::string_view encoded_key) const {
    auto bytes = Decode(encoded_key);
    if (!bytes || bytes->size() != 32u) {
      return false;
    }
    auto key = crypto::keypair::PublicKey::FromEd25519PublicKey(
        base::span(*bytes).first<32u>());
    return crypto::sign::Verify(crypto::sign::ED25519, key,
                                base::as_byte_span(signing_input), signature);
  }
};

std::optional<Jws> ReadJws(std::string_view compact, std::string_view type) {
  const auto parts = base::SplitStringPiece(compact, ".", base::KEEP_WHITESPACE,
                                             base::SPLIT_WANT_ALL);
  if (parts.size() != 3 || parts[0].size() > 256u || parts[2].size() != 86u) {
    return std::nullopt;
  }
  auto header = ReadJson(parts[0]);
  auto signature = Decode(parts[2]);
  if (!header || header->size() != 3 || Text(*header, "alg") != "Ed25519" ||
      Text(*header, "typ") != type || !Identifier(Text(*header, "kid")) ||
      !signature || signature->size() != 64u) {
    return std::nullopt;
  }
  return Jws{compact.substr(0, parts[0].size() + 1 + parts[1].size()),
             parts[1], std::string(Text(*header, "kid")), std::move(*signature)};
}

std::optional<base::Time> Date(const base::DictValue& dict,
                              std::string_view name) {
  const double seconds = dict.FindDouble(name).value_or(0);
  if (seconds < 1 || seconds > 253402300799.0 || std::floor(seconds) != seconds) {
    return std::nullopt;
  }
  return base::Time::FromSecondsSinceUnixEpoch(seconds);
}

}  // namespace

std::optional<Configuration> VerifyConfiguration(
    const base::DictValue& envelope,
    std::string_view root,
    std::string_view installation) {
  const auto manifest = Text(envelope, "key_manifest");
  const auto document = Text(envelope, "signed_configuration");
  if (envelope.size() != 2 || !Uuid(installation) || root.size() != 43 ||
      manifest.size() > 4096 || document.size() > kMaxConfigurationResponseSize) {
    return std::nullopt;
  }
  auto signed_keys = ReadJws(manifest, kManifestType);
  if (!signed_keys || signed_keys->kid != kRootId || !signed_keys->Verify(root)) {
    return std::nullopt;
  }
  auto keyset = ReadJson(signed_keys->payload);
  auto signed_document = ReadJws(document, kConfigurationType);
  if (!keyset || keyset->size() != 5 || keyset->FindInt("schema_version") != 1 ||
      !signed_document) {
    return std::nullopt;
  }
  const int keyset_version = keyset->FindInt("version").value_or(0);
  const auto not_before = Date(*keyset, "nbf");
  const auto keyset_expiry = Date(*keyset, "exp");
  const auto* keys = keyset->FindList("keys");
  if (keyset_version < 1 || !not_before || !keyset_expiry ||
      *not_before >= *keyset_expiry || !keys || keys->empty() || keys->size() > 4u) {
    return std::nullopt;
  }
  std::set<std::string_view> ids;
  std::string_view public_key;
  for (const auto& value : *keys) {
    const auto* key = value.GetIfDict();
    if (!key || key->size() != 2) {
      return std::nullopt;
    }
    const auto id = Text(*key, "kid");
    const auto encoded = Text(*key, "x");
    auto public_bytes = Decode(encoded);
    if (!Identifier(id) || id == kRootId || !ids.insert(id).second ||
        !public_bytes || public_bytes->size() != 32u) {
      return std::nullopt;
    }
    if (id == signed_document->kid) {
      public_key = encoded;
    }
  }
  if (public_key.empty() || !signed_document->Verify(public_key)) {
    return std::nullopt;
  }
  auto config = ReadJson(signed_document->payload);
  if (!config || config->size() != 10 || config->FindInt("schema_version") != 1 ||
      Text(*config, "aud") != installation ||
      config->FindInt("keyset_version") != keyset_version) {
    return std::nullopt;
  }
  const int version = config->FindInt("version").value_or(0);
  const auto revision = Text(*config, "revision");
  const auto issued = Date(*config, "iat");
  const auto expires = Date(*config, "exp");
  const auto* pharmacy = config->FindDict("pharmacy");
  const auto* groups = config->FindList("groups");
  const auto* dashboard = config->FindDict("dashboard");
  if (version < 1 || !Uuid(revision) || !issued || !expires ||
      *issued < *not_before || *expires <= *issued || *expires > *keyset_expiry ||
      *expires - *issued > base::Days(7) || !pharmacy || !Organization(*pharmacy) ||
      !groups || groups->size() > 64 || !dashboard || !Dashboard(*dashboard)) {
    return std::nullopt;
  }
  std::set<std::string_view> group_ids;
  for (const auto& value : *groups) {
    const auto* group = value.GetIfDict();
    if (!group || !Organization(*group) ||
        !group_ids.insert(Text(*group, "id")).second) {
      return std::nullopt;
    }
  }

  const std::string hash =
      crypto::SHA256HashString(std::string(manifest) + '\n' + std::string(document));
  return Configuration{version, keyset_version, std::string(revision),
                       std::string(manifest), base::ToLowerASCII(base::HexEncode(hash)),
                       *issued, *expires,
                       base::DictValue()
                           .Set("version", version)
                           .Set("revision", revision)
                           .Set("pharmacy", pharmacy->Clone())
                           .Set("groups", groups->Clone())
                           .Set("dashboard", dashboard->Clone())};
}

}  // namespace ph_activation
