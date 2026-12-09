# Activation du navigateur ph sur macOS

`ph://activation/` est une WebUI embarquée. Elle s’ouvre au premier lancement d’un profil normal si l’installation attend l’activation, la reprise ou la réactivation. L’accès à l’onglet ordinaire reste possible hors ligne. La WebUI affiche l’état renvoyé par le processus navigateur et transmet seulement la saisie, le renvoi, la validation et les demandes explicites de reprise. Le logo de ph.fr, DM Sans et Fraunces sont empaquetés avec les ressources. Les licences OFL accompagnent les fichiers de police.

## Contrat avec ph.fr

Le processus navigateur utilise l’API `/api/v2/browser` de ph.fr. Il crée l’identifiant UUIDv4 et la clé avant le premier appel. Il enchaîne la validation SMS, le défi DPoP, le jeton et la lecture du rattachement. La remontée d’état technique se fait environ toutes les 60 secondes avec variation de cadence et temporisation après erreur réseau. Le processus applique les délais signalés par le serveur. Le code, l’OTP, la preuve, le jeton et les réponses brutes restent en mémoire.

La requête est préparée par `network::SimpleURLLoader`, vers une origine HTTPS fixée à la compilation. Le transport omet cookies et redirections et borne la taille et la durée des réponses. La WebUI fonctionne avec une politique interdisant les connexions et les formulaires réseau du renderer. Elle reçoit l’étape, les délais, un suffixe téléphonique de quatre chiffres et le nom de l’officine et de ses groupements.

La validation enregistre un état de reprise avant l’appel de confirmation. Si la réponse disparaît, la prochaine tentative utilise la même clé pour demander un jeton. Le serveur décide si l’identité a été créée. À la révocation, le navigateur enregistre l’état, abandonne le jeton, supprime la configuration locale et ouvre l’écran de réactivation dans un onglet de profil normal quand disponible. Les favoris et les données du profil restent en place.

## Accueil professionnel et cache

Le bouton « Accéder à mon espace » ouvre `ph://ph-home/` (`chrome://ph-home/` en interne). L’adresse `ph://home/` ouvre le même espace. Le démarrage normal d’une installation activée l’utilise à la place de l’onglet de démarrage par défaut. Les URL choisies par l’utilisateur, la restauration de session, les onglets épinglés et la navigation privée suivent le parcours Chromium. « Nouvel onglet » ouvre la page ordinaire.

La synchronisation est amorcée après la première authentification avec présence acceptée, puis environ toutes les cinq minutes, au rythme des heartbeats et avec variation de cadence. Elle récupère la livraison sous DPoP et transmet l’ETag du cache valide. Après erreur, une temporisation exponentielle s’applique et le cache précédent est conservé. Le processus navigateur vérifie le manifeste ancré dans le build, la signature, l’UUID d’installation, les versions, la validité et le schéma déclaratif. Le fichier `ph-configuration.json` se trouve dans le répertoire de données du navigateur. Le processus acquitte après écriture atomique réussie. Il relit et revérifie le fichier au démarrage sans attendre le réseau.

L’accueil embarque le même rendu Vue que `/accueil` et l’aperçu de ph.fr. Il demande la projection v2 des publications et relit les caches v1. La WebUI en profil normal reçoit la configuration validée et les résultats des opérations de widgets autorisées. Le processus navigateur signe les requêtes vers l’origine configurée et utilise la session ph.fr du profil pour les tâches, les échéances, les notes et les statistiques réservées au compte. La connexion s’effectue dans un onglet ordinaire. Les données personnelles restent en mémoire et sont revalidées au retour sur l’accueil. Les protections restent gérées par Chromium et les extensions signées.

## Trousseau et build de distribution

`he run` et `he run-demo` ouvrent l’accueil embarqué sur le même profil enrôlé `build/local-run/ph-local`. Le lanceur réutilise le serveur Laravel sur `127.0.0.1:8000`, son API normale `/api/v2/browser` et le PostgreSQL local. Il transmet au build de développement la clé publique `BROWSER_CONFIGURATION_ROOT` du `.env` local. Laravel signe la configuration avec le manifeste et le signataire configurés. Avec `BROWSER_SMS_TRANSPORT=test`, le SMS simulé est consommé à la première activation uniquement. Un build de distribution désactive ce lancement via `ph_activation_enable_local=false`.

Une officine sans publication locale reçoit une page signée avec l’horloge et les actualités. Dès qu’une publication s’applique, le portail suit sa disposition.

Pour tester la barre latérale et le catalogue, lancez `source ./dev.sh` puis `he activation-test` depuis `helium-macos`. La commande démarre ph.fr en local, active une officine fictive via l’écran ph avec un SMS simulé et ouvre l’accueil. Les données de test restent dans `build/activation-test/`. Le profil est réutilisé à chaque lancement. `he activation-test b` ouvre un profil rattaché à une autre officine fictive.

Pour la recette Vaultwarden, la commande `bash lab.sh demo a-team` dans `ph.fr/tests/Integration/vaultwarden` ouvre un profil macOS dédié avec Bitwarden et son certificat client de test. Bitwarden se connecte au compte fictif du profil et déverrouille le coffre au démarrage. Le navigateur propose l’activation contre `http://127.0.0.1:8766/api/demo/v2/browser/` avec des codes et un transport SMS de développement. Le client de démo utilise une clé logicielle persistée dans le profil et une racine de configuration propre au laboratoire. Le répertoire de données doit être explicitement fourni avec un des quatre noms de profils du laboratoire. Les états d’activation et les caches de démo et de distribution sont stockés sous des clés et fichiers distincts.

Utiliser le bundle ph dédié signé avec le compte de distribution ph et un groupe de trousseau présent dans ses entitlements. L’origine et le groupe sont des valeurs publiques du build.

| Variable de préparation | Usage |
| --- | --- |
| `PH_ACTIVATION_SERVER_ORIGIN` | Origine HTTPS canonique, `https://ph.fr` par défaut. Même valeur que `BROWSER_DEVICE_ORIGIN` dans l’environnement Laravel correspondant. |
| `PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP` | Groupe de trousseau attribué au bundle ph, par exemple le groupe `.unexportable-keys` du bundle une fois son identité et la signature configurées. |
| `ph_activation_server_origin` et `ph_activation_keychain_access_group` | Arguments GN correspondants pour une sortie de compilation déjà préparée. |
| `PH_CONFIGURATION_ROOT_PUBLIC_KEY` ou `ph_configuration_root_public_key` | Clé publique brute Ed25519 en base64url, identique à `BROWSER_CONFIGURATION_ROOT` côté Laravel. Le téléchargement est désactivé lorsqu’elle est absente. |

La production prend en charge le chemin Secure Enclave du fournisseur natif Chromium. Le tag du trousseau est propre à l’UUID de l’installation. Le navigateur exige une correspondance exacte du tag et du label de clé. Local State contient l’état, l’UUID et le label public de recherche du trousseau, avec une identité par compte macOS et répertoire de données ph. Une indisponibilité du groupe, du trousseau ou du Secure Enclave laisse la navigation accessible et affiche un échec d’accès à la clé. Un build signé ad hoc permet de vérifier les écrans et cet échec dans un profil de test.

La qualification de la distribution doit être effectuée avec un bundle signé et habilité, puis testée sur les comptes macOS et matériels effectivement supportés. Windows et Linux nécessitent leurs adaptateurs de stockage dédiés. La rotation de clé par l’API est disponible côté serveur. Le client macOS de cette phase utilise le parcours de réactivation pour remplacer une identité perdue ou révoquée.

## Compilation ciblée et rebase

`he custom` compile l’accueil avec `npm run build:browser-home` depuis le dépôt ph.fr situé à côté de `helium-macos`. `PH_DASHBOARD_SOURCE_DIR` permet de désigner un autre checkout qui contient les dépendances Node. Pour un build préparé séparément, renseigner `PH_HOME_ASSETS_DIR` avec le dossier contenant `home.js` et `home.css` produits par cette même commande. L’étape copie ces ressources et les fichiers de `chromium/`, puis applique `activation.patch`. Le patch rattache les WebUI, la préférence, le démarrage, le cycle de vie du service et le paquet de ressources. La plage GRIT dédiée commence à 64000.

Depuis `helium-macos` avec les dépendances présentes et la sortie déjà configurée

```sh
source ./dev.sh
he custom
cd build/src
buildtools/mac/gn gen out/Default --fail-on-unused-args
third_party/siso/cipd/siso ninja -C out/Default ph_activation_unittests
out/Default/ph_activation_unittests
```

Les tests natifs couvrent DPoP, la révocation, le cache hors ligne, l’expiration, le refus d’une version obsolète, la réutilisation de l’ETag et le reçu après écriture. Le contrat serveur et la mise en service des clés et du SMS se trouvent dans `ph.fr/docs/browser-device-api.md` et `ph.fr/docs/browser-v2.openapi.json`.

## Validation entre les dépôts

Depuis ph.fr, exécuter `php tests/Integration/browser-device-native.php /chemin/vers/ph_activation_unittests`. Le test utilise le client natif et le noyau Laravel dans un échange local, avec un fournisseur de clés logiciel réservé au test. Il couvre l’activation, la signature de livraison, le reçu, le redémarrage hors ligne, l’ETag, l’indisponibilité du signataire, la révocation et la réactivation.

Depuis `helium-macos`, exécuter `node devutils/check_ph_browser.mjs` avec Node récent. Il lance le bundle compilé dans un profil jetable. Il vérifie le rendu d’une configuration de test, le retrait des contenus expirés, le retour au nouvel onglet ordinaire, la restriction réseau de la WebUI et l’isolement des pages ordinaires et privées.

Pour vérifier le portage des patchs, fournir le commit de `helium-chromium`, l’archive Chromium de ce commit et l’archive source macOS correspondante.

```sh
python3 devutils/check_ph_rebase.py <commit-helium> <archive-chromium> <archive-source-macos>
```

Le contrôle extrait les fichiers concernés, applique les hunks amont dans l’ordre et vérifie les patchs ph. Le portage sur Helium macOS `3c4995d`, Helium `0567ab84` et Chromium `158.0.8127.88` a validé 63 fichiers, 86 patchs amont et les sept patchs ph.
