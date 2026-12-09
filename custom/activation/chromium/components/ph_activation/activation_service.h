// ph Browser customization.
#ifndef COMPONENTS_PH_ACTIVATION_ACTIVATION_SERVICE_H_
#define COMPONENTS_PH_ACTIVATION_ACTIVATION_SERVICE_H_

#include <deque>
#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "net/base/backoff_entry.h"
#include "url/gurl.h"

class PrefRegistrySimple;
class PrefService;

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
}  // namespace network

namespace ph_activation {

inline constexpr char kHost[] = "activation";
inline constexpr char kUrl[] = "chrome://activation/";
inline constexpr char kHomeHost[] = "ph-home";
inline constexpr char kHomeAliasHost[] = "home";
inline constexpr char kHomeUrl[] = "chrome://ph-home/";
inline constexpr char kNavigationHeader[] = "X-Ph-Navigation";

struct Configuration;

class ActivationService {
 public:
  using KeyGenerator =
      base::RepeatingCallback<std::optional<std::string>(std::string)>;
  using ProofSigner = base::RepeatingCallback<std::optional<std::string>(
      std::string, std::string, std::string, std::string, std::string,
      std::string)>;

  ActivationService(PrefService* prefs,
                    scoped_refptr<network::SharedURLLoaderFactory> factory,
                    base::RepeatingClosure on_revoked,
                    KeyGenerator generate_key = {},
                    ProofSigner sign_proof = {},
                    std::optional<std::string> configuration_root = {},
                    base::FilePath configuration_path = {},
                    bool demo = false,
                    bool local = false);
  ~ActivationService();

  static void RegisterPrefs(PrefRegistrySimple* registry);
  static ActivationService* Get();
  static const std::string& BrowserRunId();
  static void Initialize(PrefService* prefs,
                         scoped_refptr<network::SharedURLLoaderFactory> factory,
                         base::RepeatingClosure on_revoked,
                         base::FilePath configuration_path);
  static void Shutdown();

  bool ShouldShowOnStartup() const;
  base::DictValue GetState() const;
  base::DictValue GetHomeState() const;
  GURL GetPresentationUrl() const;
  GURL GetHomeOrigin() const;
  GURL GetHomeSignInUrl() const;
  void RefreshHomeConfiguration();
  struct HomeAuthorization {
    GURL url;
    std::string token;
    std::string proof;
    int configuration_version;
  };
  using HomeAuthorizationReply =
      base::OnceCallback<void(std::optional<HomeAuthorization>)>;
  void AuthorizeHomeRequest(std::string method, std::string path,
                            HomeAuthorizationReply reply);
  void AuthorizePartnerNavigation(const GURL& url,
                                  HomeAuthorizationReply reply);
  void UpdatePartnerLease(std::string lease, bool close,
                          base::OnceCallback<void(bool)> reply);
  bool IsHomeAuthorizationCurrent(const HomeAuthorization& authorization) const;
  base::CallbackListSubscription Observe(base::RepeatingClosure callback);

  void Begin(std::string code);
  void Resend();
  void Verify(std::string otp);
  void Retry();
  void Reset();
  bool CanOpenSpace() const;

  bool HasSidebar() const;
  const base::DictValue& sidebar() const { return sidebar_; }
  using SidebarReply = base::OnceCallback<void(std::optional<base::DictValue>)>;
  void FetchAppCatalog(SidebarReply reply);
  void UpdateSidebarApp(std::string app_id, bool add, SidebarReply reply);

  struct DomainReputation {
    enum class Classification {
      kFavorable,
      kCaution,
      kSuspect,
      kDangerous,
      kUnknown,
    };
    int score;
    Classification classification;
    bool has_signals;
  };
  using ReputationReply =
      base::OnceCallback<void(std::optional<DomainReputation>)>;

  // An empty handle means the service is unavailable. Releasing a live handle
  // cancels the lookup and suppresses its callback.
  base::ScopedClosureRunner LookupDomainReputation(std::string host,
                                                  ReputationReply reply);

 private:
  enum class Identity { kDraft, kPending, kActivated, kRevoked };
  enum class Screen { kActivation, kOtp, kPreparing, kReady, kRevoked };
  enum class Endpoint {
    kStart,
    kResend,
    kVerify,
    kChallenge,
    kToken,
    kMe,
    kHeartbeat,
    kConfiguration,
    kAcknowledgeConfiguration,
    kSidebar,
    kAppCatalog,
    kAppCatalogV2,
    kUpdateSidebar
  };
  struct Response {
    int status = 0;
    base::DictValue json;
    std::string nonce;
    base::TimeDelta retry_after;
  };
  using Reply = base::OnceCallback<void(Response)>;

  void AuthorizePartnerRequest(std::string method, const GURL& url,
                               std::string nonce,
                               HomeAuthorizationReply reply);
  bool IsPartnerAuthorizationCurrent(const HomeAuthorization& authorization) const;

  void Save(Identity identity, base::OnceClosure done = {});
  void Finish(std::string error = {});
  void KeyGenerated(std::string code, std::optional<std::string> label);
  void SendStart(std::string code);
  void OnSms(Response response, bool resend);
  void SendVerification(std::string otp);
  void OnVerified(Response response);
  void Refresh();
  void Authenticate();
  void OnChallenge(Response response);
  void OnToken(Response response);
  void GetIdentity();
  void OnIdentity(Response response);
  void SendHeartbeat();
  void OnHeartbeat(Response response);
  void FetchConfiguration();
  void OnConfiguration(Response response);
  void ConfigurationLoaded(std::optional<Configuration> cached);
  void ConfigurationWritten(Configuration next, bool written);
  void ConfigurationCommitted();
  void OnConfigurationAcknowledged(Response response);
  void FinishConfigurationSync(bool success, base::TimeDelta retry = {});
  void ScheduleConfigurationExpiry();
  void ClearConfiguration();
  void RefreshFailed(Response response);
  bool HandleRevocation(const Response& response);
  void ScheduleRefresh(base::TimeDelta delay);
  void SyncSidebar();
  void SidebarRequest(Endpoint endpoint, base::DictValue body,
                      SidebarReply reply);
  void OnSidebarResponse(Endpoint endpoint, SidebarReply reply,
                         Response response);
  void ClearSidebar();

  static std::string_view Path(Endpoint endpoint);
  GURL EndpointUrl(Endpoint endpoint) const;
  static bool IsGet(Endpoint endpoint);
  static bool IsSidebarEndpoint(Endpoint endpoint);
  static bool IsCatalogEndpoint(Endpoint endpoint);
  void Request(Endpoint endpoint, base::DictValue body, std::string nonce,
               Reply reply);
  void Send(Endpoint endpoint, std::string body, std::string token, Reply reply,
            std::optional<std::string> proof);
  void RequestComplete(Endpoint endpoint, Reply reply,
                       std::optional<std::string> body);
  void ClearSession();

  const raw_ptr<PrefService> prefs_;
  const scoped_refptr<network::SharedURLLoaderFactory> factory_;
  const scoped_refptr<base::SequencedTaskRunner> key_tasks_;
  const base::RepeatingClosure on_revoked_;
  const KeyGenerator generate_key_;
  const ProofSigner sign_proof_;
  const bool demo_;
  const bool local_;
  const GURL origin_;
  const std::string configuration_root_;
  const base::FilePath configuration_path_;
  const scoped_refptr<base::SequencedTaskRunner> configuration_tasks_;
  Identity identity_ = Identity::kDraft;
  Screen screen_ = Screen::kActivation;
  bool busy_ = false;
  bool recovery_from_verify_ = false;
  int attempts_ = 0;
  std::string error_;
  std::string id_;
  std::string key_label_;
  std::string token_;
  base::TimeTicks token_expires_;
  std::string session_;
  std::string session_nonce_;
  std::string suffix_;
  base::Time session_expires_;
  base::Time otp_expires_;
  base::Time resend_after_;
  std::string start_digest_;
  std::string start_request_;
  std::string resend_request_;
  std::string pharmacy_;
  base::ListValue groups_;
  net::BackoffEntry backoff_;
  net::BackoffEntry configuration_backoff_;
  base::OneShotTimer refresh_timer_;
  base::OneShotTimer configuration_expiry_;
  base::TimeTicks next_configuration_sync_;
  base::TimeTicks next_home_refresh_;
  std::unique_ptr<Configuration> configuration_;
  bool configuration_cache_loaded_ = true;
  int acknowledged_configuration_ = 0;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  std::unique_ptr<network::SimpleURLLoader> sidebar_loader_;
  bool sidebar_pending_ = false;
  std::deque<base::OnceClosure> sidebar_queue_;
  bool sidebar_supported_ = false;
  std::string sidebar_pharmacy_;
  base::TimeTicks next_sidebar_sync_;
  base::DictValue sidebar_;
  base::RepeatingClosureList changes_;
  base::WeakPtrFactory<ActivationService> sidebar_weak_{this};
  base::WeakPtrFactory<ActivationService> weak_{this};
};

}  // namespace ph_activation
#endif  // COMPONENTS_PH_ACTIVATION_ACTIVATION_SERVICE_H_
