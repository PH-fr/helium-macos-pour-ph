# Développement du navigateur ph sur macOS

Ces consignes concernent le dépôt `helium-macos`, ses scripts et sa personnalisation ph. Le sous-module amont `helium-chromium` a son propre `AGENTS.md`.

## Compiler et lancer

Depuis la racine du dépôt, charger les commandes de développement avec `source ./dev.sh` dans zsh. Les commandes de build supposent les sources Chromium préparées.

| Commande | Comportement |
| --- | --- |
| `he build` | Applique les personnalisations de `custom/`, compile Chromium et assemble le bundle de développement `ph.app` avec Ghostery. L’étape de personnalisation embarque les assets de l’accueil produits par `npm run build:browser-home` dans le dépôt voisin `ph.fr`. |
| `he run` et `he run-demo` | Appellent le même lanceur. Il réutilise le dernier build, prépare le bundle local dans `build/local-run/` et lance le navigateur avec le profil persistant `build/local-run/ph-local`. |
| `he activation-test [a\|b]` | Exécute la recette d’enrôlement d’une officine fictive avec un profil distinct dans `build/activation-test/`. |
| `he cyber-demo` | Ouvre le parcours de démo cybersécurité dédié. |

Après une modification du navigateur ou du rendu embarqué, utiliser `he build && he run-demo`. Pour rouvrir le dernier build, `he run-demo` suffit. Voir `dev.sh`, `devutils/shared.sh` et `custom/activation/README.md`.

## Environnement local et accueil

- Le lanceur de `he run` et `he run-demo` démarre ou réutilise Laravel sur `127.0.0.1:8000` avec l’API normale `/api/v2/browser` et le PostgreSQL configuré dans le `.env` local de `ph.fr`. `PH_DASHBOARD_SOURCE_DIR` permet de viser un autre checkout.
- Au premier lancement d’un profil vierge, entrer le code d’activation de l’officine. Le lanceur valide le SMS simulé avec `BROWSER_SMS_TRANSPORT=test`. Le profil garde l’enrôlement entre les lancements.
- L’enrôlement rattache le poste à l’officine pour `ph://ph-home/`. Le compte ph.fr se connecte séparément avec une session nominative. Les widgets personnels de l’accueil exigent l’accès de ce compte à l’officine du poste.
- L’accueil embarqué et `/accueil` en contexte officine avec publication partagent le rendu du portail. La logique métier, les widgets et la proposition de niveaux d’habilitation sont documentés dans `../ph.fr/AGENTS.md`. Aujourd’hui, la gestion repose sur les rôles et les périmètres ph.fr.
