# Runbook — quant-modeling auto-hébergé (blueprint WP 14)

Le site est servi **depuis le serveur perso**, joignable en HTTPS sur
`https://quant.tramonihadrien.com` **via un tunnel Cloudflare** : aucun port
n'est ouvert sur la box, l'IP résidentielle reste masquée, le certificat TLS est
géré par Cloudflare.

```
Navigateur ─HTTPS→ Cloudflare ─tunnel sortant→ conteneur cloudflared ─http→ conteneur quant-modeling
                                                                          (nginx → uvicorn)
                                                                              │
                                                              data-ingest-postgres (prix + macro)
     volumes : qm_data (comptes + portefeuilles, JSON)   ·   qm_logs
```

Tout se passe dans le **worktree dédié** `~/quant-modeling-prod` (branche
`main`), isolé de `~/quant-modeling` où d'autres sessions travaillent.

---

## Le modèle de maintenance (à lire en premier)

Il y a **deux dossiers**, chacun son rôle. Ils partagent le même dépôt git
(`git worktree`) — pas de duplication, presque pas d'espace disque en plus.

| Dossier | Rôle | Ce que tu y fais |
|---|---|---|
| `~/quant-modeling` | **Développement**. Branches, éditions, `npm run dev`, commits, PRs. Les sessions Claude travaillent ici. | tout le dev |
| `~/quant-modeling-prod` | **Le site en ligne, uniquement.** Toujours sur `main`. | `./scripts/deploy.sh` — c'est à peu près tout |

**Pourquoi un dossier séparé ?** Pour que le site en prod ne soit jamais cassé
par une édition de dev en cours. Ce n'est pas plus compliqué : c'est la
séparation dev/prod standard sur une machine. Le conteneur qui tourne est
construit à partir d'une **image**, il ne lit plus les fichiers du dossier une
fois démarré — seul `deploy.sh` s'en sert (pour reconstruire l'image).

### La boucle quotidienne : une commande

```bash
cd ~/quant-modeling-prod && ./scripts/deploy.sh
```

`deploy.sh` fait tout : `git pull` de `main` → reconstruit l'image en
l'étiquetant avec le SHA du commit → `up -d` → attend que `/health` réponde.
Idempotent, tu peux le relancer sans risque.

### Déploiement continu : fusionner dans `main` met en ligne

Un timer `systemd` (utilisateur) lance `scripts/auto-deploy.sh` dans
`~/quant-modeling-prod` toutes les deux minutes :

1. rien de neuf sur `origin/main` → rien ne se passe ;
2. un job de la CI a échoué → le commit n'est pas déployé ;
3. la CI GitHub du commit tourne encore → on attend le passage suivant, sauf si
   la pull request fusionnée l'a déjà passée (below) ;
4. tout est vert → avance rapide, puis `scripts/deploy.sh` ;
5. le déploiement échoue (build, `/health`) → retour au commit précédent, qui
   est redéployé (son image, étiquetée par son SHA, est encore là), et l'unité
   finit en `failed`.

**What the CI gate waits for.** A merge commit whose git tree is exactly that of
its pull request's head, with every check a success there, is deployed without
waiting for the CI of `main`, which would test the same bytes again. That CI still
runs: if it fails after the deployment, the site is not rolled back, so look at it.
When the trees differ (`main` moved under the pull request, a squash, a direct
push), the server waits for the CI of `main` as before. `publish-image` is never
waited for: `deploy.sh` builds its own image. A production Dockerfile that no longer
builds is thus found by the server's own build, before the swap: the site stays up and
the commit is marked failed. `AUTODEPLOY_IGNORE=` (empty) in the unit's environment
waits for `publish-image`, and so for the CI of `main`, every time.

GitHub runs one CI at a time on `main`. The CI of a merge made while the previous
one's still runs lists no check until that one ends; the server then relies on the
pull request, which must have passed every check that the previous commit lists.

A pull request retargeted to `main` from another branch keeps the checks of its old
base: push to it, so that its CI runs again, before merging it.

**The public address is checked too** (#1062). Once the site answers on
`127.0.0.1`, `deploy.sh` waits up to about a minute and a half (longer when each
try times out; five tries only when it was already down before) for `QM_PUBLIC_URL/health` through the tunnel, and compares with what
it answered before the swap:

| Public address after the swap | What `deploy.sh` does |
|---|---|
| it answers | success |
| it was already down before | success, with a warning |
| no answer, or a refusal (4xx): the network or Cloudflare | success, with a warning |
| down, and this deployment recreated the tunnel | puts back the tunnel of the commit before, alone. If the address answers again, the deployment **fails** |
| down with the earlier tunnel too, HTTP 530 (no tunnel connects) or another error of Cloudflare | success, with a warning |
| HTTP 502: the tunnel does not reach the site | the deployment **fails** |

A failure makes `auto-deploy.sh` go back to the previous commit, as for the local
check; after a `deploy.sh` run by hand, it is yours to do. The result is in the
GitHub deployment's status. To put back a tunnel by hand, from
`~/quant-modeling-prod`:

```bash
git show <previous commit>:docker-compose.prod.yml > /tmp/compose-before.yml
docker compose --project-directory "$PWD" -f /tmp/compose-before.yml --profile tunnel \
  up -d --no-deps --force-recreate cloudflared
```

After a healthy deploy, `deploy.sh` removes the older commit-tagged images and keeps
only the deployed one and the previous one (the rollback target), so they no longer
pile up at ~1 GB per deploy.

Un commit qui a échoué n'est pas retenté : pousser un correctif. Chaque
tentative apparaît dans *Deployments* sur la page GitHub du dépôt.

```bash
cp deploy/autodeploy@.service deploy/autodeploy@.timer ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now autodeploy@quant-modeling-prod.timer

journalctl --user -u 'autodeploy@*' -f    # suivre
systemctl --user --failed                  # un déploiement annulé
systemctl --user disable --now autodeploy@quant-modeling-prod.timer   # couper
```

C'est le serveur qui tire, pas GitHub qui pousse : aucun port n'est ouvert, et
un runner Actions auto-hébergé sur un dépôt public laisserait une pull request
exécuter du code ici. Le retour arrière porte sur l'image et le code, pas sur
le volume `qm_data` : un commit qui change le format des données stockées ne se
défait pas ainsi (les sauvegardes du §5 sont là pour cela). Le script et les
deux unités sont les mêmes dans `portfolio` et `data-ingest`.

`./scripts/deploy.sh` reste utilisable à la main ; il ne tire pas un commit que
le déploiement continu a dû annuler.

### D'où vient le nouveau code ?

La réécriture (blueprint WP 00–14) **est fusionnée dans `main`** ; les branches
`web/rewrite` et `web/14-deploy` ont été supprimées. Un seul tronc désormais.

- **Développer** : une branche dans `~/quant-modeling` → commit → `gh pr create`
  vers `main` → merge.
- **Mettre en ligne** : rien à faire, le merge suffit (ci-dessus). À la main :
  `cd ~/quant-modeling-prod && ./scripts/deploy.sh`.

C'est tout. (La branche `core/dates-conventions`, si elle existe encore, est du
travail C++ séparé qui devra être rebasé sur `main`.)

### Ce qui tourne tout seul

- **Reboot** : `systemd` relance la stack (§5) — rien à faire.
- **Sauvegardes** : le timer `systemd` fait un dump chaque nuit (§5) — rien à
  faire une fois installé.
- **Auto-guérison** : `restart: unless-stopped` sur les conteneurs — si l'app
  ou le tunnel plante, Docker les relance.
- **Stopping the app** (issue #865): `docker stop`, or the swap of a deployment,
  gives the requests in progress 8 s, then runs the API's shutdown hooks (audit
  events flushed to Kafka, or written to the spool). An idle container stops in
  under a second; about 10 s when Kafka does not answer. Docker kills it after
  `stop_grace_period` (60 s). `docker logs` must end with `Application shutdown
  complete` and `entrypoint: stopped`.
- **Calibrations Heston/SLV** : un fil de l'API calibre chaque nouveau
  snapshot de chaîne d'options avant la première requête
  (`QM_CALIBRATION_WARMUP=1`, `api/app/calibration_warmup.py`) et les range
  dans le volume `qm_data` (`calibrations/`). Les logs `calibration warm-up`
  disent ce qui est prêt. Rien à faire ; supprimer `calibrations/` ne fait
  que recalibrer.

### Le seul fichier non versionné : `.env`

`~/quant-modeling-prod/.env` contient les secrets (JWT, mot de passe PG, jeton du
tunnel) et **n'est nulle part dans git**. Garde-en une copie hors du dossier :

```bash
cp ~/quant-modeling-prod/.env ~/quant-modeling-prod-env.bak   # à refaire si tu changes .env
```

Ce n'est pas critique si tu le perds (JWT régénérable, mot de passe PG dans
`~/data-ingest/.env`, jeton récupérable dans le dashboard Cloudflare), juste
pénible.

### Si le worktree part en vrille

Il ne peut pas vraiment : `~/quant-modeling-prod/.git` est juste un petit
fichier qui pointe vers le vrai dépôt. En cas de doute, on le recrée en 2 s
sans toucher au site (qui tourne depuis l'image) :

```bash
git worktree remove --force ~/quant-modeling-prod
git worktree add ~/quant-modeling-prod <branche-de-déploiement>
cp ~/quant-modeling-prod-env.bak ~/quant-modeling-prod/.env
cd ~/quant-modeling-prod && ./scripts/deploy.sh
```

**Deux règles :** ne jamais `rm -rf ~/quant-modeling-prod` (utiliser
`git worktree remove`), et ne pas y faire `git checkout` d'une branche au hasard
(la prod suit UNE branche).

---

## Prérequis serveur (une fois)

- Docker + plugin `docker compose` v2, l'utilisateur dans le groupe `docker`.
- Le réseau docker partagé avec la stack data-ingest :
  ```bash
  docker network inspect dataplatform >/dev/null 2>&1 || docker network create dataplatform
  ```
- La stack `~/data-ingest` up (Postgres des prix/macro). Sans elle, l'app démarre
  quand même mais les pages *Market* affichent une erreur.
- L'accès au **compte Cloudflare qui gère déjà `tramonihadrien.com`** (le domaine
  y est déjà délégué — cf. §2).
- Le **NVIDIA Container Toolkit** (runtime `nvidia` de Docker ; déjà là, il sert
  aussi au `llama-server` d'AgenticEnv). `docker-compose.prod.yml` réserve les
  GPU au conteneur `app` pour le Monte-Carlo GPU (WP 19) : **sans ce runtime, le
  conteneur refuse de démarrer**. Vérifier : `docker info | grep -i runtimes`
  doit lister `nvidia`. Serveur sans GPU : retirer le bloc `reservations` du
  compose — l'image, elle, marche telle quelle et price sur CPU.

---

## §1 — Le worktree

Déjà créé si tu lis ceci depuis `~/quant-modeling-prod`. Pour le recréer :

```bash
cd ~/quant-modeling
git fetch origin
git worktree add ~/quant-modeling-prod main
cd ~/quant-modeling-prod
```

Pour le supprimer proprement un jour : `git worktree remove ~/quant-modeling-prod`
(jamais `rm -rf`).

---

## §2 — Cloudflare : c'est déjà fait, presque rien à toucher

`tramonihadrien.com` est **déjà géré par Cloudflare** (le DNS est délégué). Rien
à faire côté registrar. La zone sert aujourd'hui un site Google Sites (apex +
`www`) et la messagerie Google Workspace (enregistrements `MX`).

**Cible : `quant.tramonihadrien.com` affiche l'app quant-modeling ;
`tramonihadrien.com` (et `www`) le site vitrine du dépôt
[`HadrienT/portfolio`](https://github.com/HadrienT/portfolio)**, servi par le
même tunnel (§3.4).

### 2.1 — Réglages de la zone (dashboard Cloudflare)

| Réglage | Où | Valeur |
|---|---|---|
| Mode SSL/TLS | SSL/TLS → Overview | **Full (strict)** |
| Always Use HTTPS | SSL/TLS → Edge Certificates | **On** |
| Rocket Loader | Speed → Optimization → Content Optimization | **Off** (casse les SPA) |

### 2.2 — L'ancien site

Les enregistrements qui font pointer `tramonihadrien.com` / `www` vers Google
Sites (4 `A` en `216.239.x` + le `CNAME www → ghs.googlehosted.com`) seront
**remplacés automatiquement** quand tu ajoutes les hôtes publics du tunnel
(§3.3) — Cloudflare te proposera d'écraser l'enregistrement existant, tu
acceptes. **Ne touche pas** aux `MX` (ta messagerie Gmail), au `TXT`
`google-site-verification`, ni au `CNAME _domainconnect`.

---

## §3 — Créer le tunnel (dans le dashboard Cloudflare)

Approche par **jeton** : rien à installer, rien à authentifier en ligne de
commande, aucun fichier de secret à gérer — juste un copier-coller.

### 3.1 — Créer le tunnel

1. <https://one.dash.cloudflare.com> → **Networks → Tunnels → Create a tunnel**.
2. Type **Cloudflared**. Nom : `quant-modeling`. **Save tunnel**.
3. L'écran « Install and run a connector » affiche une commande du type
   `cloudflared service install eyJhI...`. **Copie juste le long jeton** (la
   partie après `install`, `eyJ...`) — pas toute la commande.

### 3.2 — Coller le jeton

Dans `~/quant-modeling-prod/.env` :

```
CLOUDFLARE_TUNNEL_TOKEN=eyJhI...            # le jeton copié
```

### 3.3 — Ajouter les hôtes publics

Toujours dans la page du tunnel, onglet **Public Hostname → Add a public
hostname**, deux fois :

| Subdomain | Domain | Path | Type | URL |
|---|---|---|---|---|
| `quant` | `tramonihadrien.com` | *(vide)* | HTTP | `app:8080` |
| *(vide)* | `tramonihadrien.com` | *(vide)* | HTTP | `portfolio:8080` |
| `www` | `tramonihadrien.com` | *(vide)* | HTTP | `portfolio:8080` |

Cloudflare crée/écrase les enregistrements DNS tout seul (un `CNAME` vers
`<id-du-tunnel>.cfargotunnel.com`, proxifié) : **aucun enregistrement DNS à
créer à la main**. `app:8080` = le conteneur de l'app, `portfolio:8080` celui
du site vitrine, joints par `cloudflared` sur le réseau docker
`quant-modeling-prod_default`.

### 3.4 — Le site vitrine sur l'apex

Jusqu'au 2026-10, l'apex et `www` servaient l'app. La bascule, dans l'ordre :

1. Hôte `quant` ajouté (§3.3), `https://quant.tramonihadrien.com/health`
   répond.
2. Console Google : ajouter le callback
   `https://quant.tramonihadrien.com/api/auth/google/callback` (§8.1).
3. Déployer quant-modeling (`./scripts/deploy.sh`) : `QM_PUBLIC_URL` vaut
   désormais le sous-domaine. Un `QM_PUBLIC_URL` ou `CORS_ALLOW_ORIGINS`
   posé dans `.env` l'emporte : le retirer ou le mettre à jour.
4. Lancer le site vitrine (`~/portfolio`, `docker compose up -d --build`, voir
   son `DEPLOY.md`), puis faire pointer l'apex et `www` sur `portfolio:8080`.
   Son nginx renvoie les anciennes routes de l'app (`/price`, `/market`, …)
   en 301 vers le sous-domaine.

---

## §4 — Premier déploiement

```bash
cd ~/quant-modeling-prod
cp .env.placeholder .env
```

Édite `.env` :

| Variable | Valeur |
|---|---|
| `CLOUDFLARE_TUNNEL_TOKEN` | le jeton copié en §3.1 (`eyJ...`) |
| `JWT_SECRET` | `openssl rand -hex 32` (nouveau) — ou recopie celui de `~/quant-modeling/.env` pour garder les sessions existantes |
| `PGPASSWORD` | **identique** à `~/data-ingest/.env` |
| `QM_WEB_PORT` | `8091` (port de debug local, lié à 127.0.0.1 uniquement) |
| `ANTHROPIC_API_KEY` | the scripting assistant's key (Anthropic Console → API keys). Optional: empty, the assistant says it is not configured. See "Scripting assistant" below |

(`CORS_ALLOW_ORIGINS` peut rester vide : le défaut couvre
`quant.tramonihadrien.com`. Le `COMMIT_SHA` est posé par `deploy.sh`. Si le jeton n'est pas encore
là, `deploy.sh` ne lance que `app` — c'est normal, relance-le après.)

Puis :

```bash
docker compose -f docker-compose.prod.yml config >/dev/null   # valide la syntaxe
./scripts/deploy.sh                                            # build + up -d + attente santé
```

Vérifications locales (marchent même avant que le DNS Cloudflare soit actif) :

```bash
curl -sf http://127.0.0.1:8091/health        # {"status":"ok","version":"<sha>"}
curl -s  http://127.0.0.1:8091/config.json   # {"apiBase":"","commitSha":"<sha>"}

# critère WP14 : la clé d'API ne fuit pas dans le bundle
docker compose -f docker-compose.prod.yml exec app \
  sh -c 'grep -rn API_KEY /usr/share/nginx/html || echo "OK — aucune occurrence"'

# le tunnel est connecté
docker compose -f docker-compose.prod.yml logs cloudflared | grep -i "Registered tunnel connection"
```

Une fois la zone Cloudflare active, **depuis n'importe où** :

```bash
curl -sf https://quant.tramonihadrien.com/health
```

Puis ouvre `https://quant.tramonihadrien.com` dans un navigateur et contrôle :

- Console : **aucune violation CSP** (teste aussi la page *Products* et la page
  *surface WebGL*, pas seulement l'accueil).
- Onglet Réseau : **aucune requête vers un domaine tiers**.
- `curl -sI -H 'Accept-Encoding: gzip' https://quant.tramonihadrien.com/ | grep -i content-encoding`
  → `gzip`.

---

## §5 — Démarrage au boot + sauvegardes

### Redémarrage automatique

```bash
sudo cp deploy/quant-modeling.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now quant-modeling.service
sudo systemctl enable docker          # docker lui-même au boot
```

Après une modification de `deploy/quant-modeling.service` dans git, recopier
le fichier et relancer `sudo systemctl daemon-reload` : systemd lit la copie de
`/etc/systemd/system/`, pas celle du dépôt.

L'unité n'est qu'une ceinture de sécurité : les conteneurs ont
`restart: unless-stopped` et dockerd les relance seul au boot. C'est pourquoi
l'unité n'a **pas** d'`ExecStop` : un `docker compose down` à l'extinction
supprimait les conteneurs, et le site ne dépendait plus que de cette unité.
Elle réessaie toutes les 30 s si docker n'est pas prêt (`Restart=on-failure`).

`data-ingest` doit aussi revenir au boot. Si ce n'est pas déjà le cas, crée une
unit analogue pour `~/data-ingest` (même modèle : `Type=oneshot`,
`RemainAfterExit=yes`, `ExecStart=/usr/bin/docker compose up -d`).

### Daily backup (volume `qm_data`)

(Rewritten in English, as the repository's convention now asks.)

Accounts, portfolios and the trial ledger, every night at 03:00, kept 14 days:
the privacy page states that duration. The GPU kernel cache is left out: it
fills itself again. The site keeps running meanwhile, and the backup takes the disk
only when nothing else asks for it.

After a change of the unit files, the server's copy in `/etc/systemd/system` does not
follow a deployment: run the `cp` and the `daemon-reload` below again.

Installing (once, needs root). Each step runs only if the one before
succeeded, so the timer starts only after a first good backup:

```bash
cd ~/quant-modeling-prod &&
  sudo cp deploy/quant-modeling-backup.{service,timer} /etc/systemd/system/ &&
  sudo systemctl daemon-reload &&
  sudo systemctl start quant-modeling-backup.service &&
  sudo systemctl enable --now quant-modeling-backup.timer
```

Then check:

```bash
systemctl list-timers quant-modeling-backup.timer   # its next run
sudo ls -lh /var/backups/quant-modeling             # one qm_data-*.tgz
```

(Paste one block at a time: `sudo` reads the terminal and swallows the commands
pasted after it.) If a step fails: `sudo journalctl -u quant-modeling-backup.service -n 30`.
To undo: `sudo systemctl disable --now quant-modeling-backup.timer`.

The archives go to `/var/backups/quant-modeling`, readable by root only since
they hold the password hashes. On the site's own disk they protect from a
mistake, not from the loss of the disk. For another disk or machine (mounted
NAS, USB disk, rclone target):

```bash
echo 'BACKUP_DEST=/mnt/nas/quant' | sudo tee /etc/quant-modeling-backup.conf
sudo systemctl start quant-modeling-backup.service     # try it now
```

Only the current destination is pruned: after such a change, move or delete the
archives of the former one, which hold accounts since deleted.

### Restoring: to be tested once installed

Into a throwaway volume, without touching the live data:

```bash
cd ~/quant-modeling-prod
sudo ./scripts/restore_data.sh /var/backups/quant-modeling/qm_data-$(date +%F).tgz --into scratch
```

It lists the files (`users/`, `portfolios/`, `backtest/`). Then
`docker volume rm qm_data_restore_check`.

After an incident, the same command without `--into scratch` replaces the live
volume (it asks for confirmation). Accounts deleted since that backup come back:
delete them again. The trial ledger is then behind the rows already stated to
the audit trail, and quant-platform reports it (§9.3).

---

## §6 — Test reboot

```bash
sudo reboot
# … au retour, SANS rien lancer à la main :
curl -sf https://quant.tramonihadrien.com/health
```

`./scripts/status.sh` doit tout afficher en vert. Si ça répond `ok`, les critères « redémarre proprement après reboot » et
« aucune action manuelle » sont validés.

---

## §7 — Durcissement Cloudflare (recommandé)

Dans le dashboard de la zone :

- **Security → WAF → Managed rules** : activer le jeu gratuit.
- **Security → Bots → Bot Fight Mode** : On.
- **Security → WAF → Rate limiting rules** : une règle sur
  `URI Path contains /api/auth/` → *Block* au-delà de ~10 req/min par IP.
- **Caching → Configuration** : *Browser Cache TTL = Respect Existing Headers*
  (nginx pose déjà `immutable` sur `/assets/` et `no-store` sur `index.html` /
  `/config.json`).

---

## §8 — Connexion Google (optionnel)

Le bouton « Continue with Google » n'apparaît que si `GOOGLE_CLIENT_ID` et
`GOOGLE_CLIENT_SECRET` sont renseignés dans `.env`. Sans eux, l'API se comporte
comme avant (comptes par mot de passe uniquement). Créer un client OAuth est
gratuit et sans rapport avec l'hébergement : seul l'identifiant Google compte.

### 8.1 — Créer le client (console Google, une fois)

1. <https://console.cloud.google.com> → créer un projet (ex. `quant-modeling`).
2. **APIs & Services → OAuth consent screen** : type *External*, nom de
   l'application, ton adresse en contact. Scopes : ceux par défaut (`openid`,
   `email`) suffisent. Tant que l'application est en mode *Testing*, seuls les
   « test users » ajoutés là peuvent se connecter ; passer en *In production*
   pour ouvrir à tout compte Google (pas de vérification requise pour ces
   scopes de base).
3. **Credentials → Create credentials → OAuth client ID** : type *Web
   application*. **Authorized redirect URIs** (à l'identique, au caractère près) :
   - prod : `https://quant.tramonihadrien.com/api/auth/google/callback`
   - dev : `http://localhost:5180/api/auth/google/callback`
4. Copier l'identifiant et le secret dans `.env` (`GOOGLE_CLIENT_ID`,
   `GOOGLE_CLIENT_SECRET`). `QM_PUBLIC_URL` vaut par défaut l'URL de prod dans
   `docker-compose.prod.yml` : ne la changer que si le domaine change.
5. `./scripts/deploy.sh` (les variables ne sont lues qu'au démarrage du conteneur).

### 8.2 — Ce qu'il faut savoir

- Un compte Google est enregistré sous `google:<sub>` (identifiant stable
  côté Google), avec l'email affiché dans la barre de navigation. Il n'est
  **pas** fusionné avec un compte par mot de passe : c'est deux comptes
  distincts, donc deux jeux de portefeuilles.
- Erreur `redirect_uri_mismatch` chez Google : l'URI enregistrée ne correspond
  pas exactement à `QM_PUBLIC_URL` + `/api/auth/google/callback`.
- Le jeton de session revient au navigateur dans le fragment d'URL
  (`/#qm_auth=…`), qui n'est jamais envoyé au serveur, puis est stocké comme
  pour la connexion par mot de passe (`localStorage`, voir WP 04).

---

## §9 — Observabilité et piste d'audit (`~/quant-platform`)

Depuis le lot WP 18b, l'API envoie ses **événements d'audit** (valorisations,
connexions, replis, accès HTTP, assistant) au Kafka de `quant-platform`, et ses
**métriques et traces** à son OTel Collector, tous deux par le réseau Docker
`dataplatform`. C'est le comportement par défaut de `docker-compose.prod.yml` :
**rien à configurer pour que ça marche**. Conception :
[`blueprint/wp/18-observability.md`](../blueprint/wp/18-observability.md).

**Si la plateforme est arrêtée, le site marche quand même.** Les événements
attendent dans le spool (`/app/logs/spool/*.jsonl`, volume `qm_logs`) et
repartent tout seuls vers Kafka quand il répond (vérifié toutes les 30 s).

### 9.1 — Le replay des valorisations (optionnel)

`POST /api/admin/replay/{event_id}` rejoue une valorisation enregistrée et dit
si elle se reproduit (`reproduced`), si une donnée de marché a été révisée
(`drifted_inputs`), si le code a changé (`drifted_code`), ou si le prix diffère
sans cause (`not_reproduced`, un bug). Il lit la base d'audit avec le rôle
**en lecture seule** `audit_reader`. Deux lignes à ajouter dans
`~/quant-modeling-prod/.env` (depuis ce dossier) :

```bash
# 1. le mot de passe du rôle audit_reader, copié sans être affiché
#    (jamais celui de writer / owner / admin) :
echo "QM_AUDIT_DB_PASSWORD=$(grep '^AUDIT_DB_READER_PASSWORD=' ~/quant-platform-prod/.env | cut -d= -f2- | awk '{print $1}')" >> .env

# 2. les comptes administrateurs, séparés par des virgules :
echo "QM_ADMIN_USERS=<nom1>,<nom2>" >> .env
```

Un compte Google s'appelle `google:<identifiant>`, pas l'email ; un compte par
mot de passe et un compte Google sont deux utilisateurs distincts. Pour lister
les noms (noms et emails seulement) :

```bash
docker exec quant-modeling python3 -c "import json; [print(n, '|', u.get('email') or '-') for n, u in json.load(open('/app/data/auth/users.json')).items()]"
```

`/api/auth/me` ouvert dans le navigateur ne marche pas pour ça : le jeton de
session est dans `localStorage` et n'est envoyé que par l'application.

puis `./scripts/deploy.sh`. Sans ces deux variables, l'endpoint répond 503
(pas de base) ou 403 (pas administrateur) ; le reste n'est pas affecté.

### 9.2 — Vérifier que ça arrive

| Question | Commande |
|---|---|
| L'API parle-t-elle à Kafka ? | `dc logs app \| grep "audit:"` — rien = tout va bien ; une ligne « Kafka is not taking events » = panne en cours |
| Des événements en attente ? | `dc exec app sh -c 'cat /app/logs/spool/*.jsonl* 2>/dev/null \| wc -l'` (0 en régime normal) |
| Ils arrivent en base ? | Grafana (`http://127.0.0.1:3100`, tunnel SSH), ou `docker exec qm-audit psql -U qm_admin -d qm_audit -c "SELECT type, count(*) FROM audit.events GROUP BY 1"` |
| Les topics Kafka | AKHQ, `http://127.0.0.1:8181` |

**Revenir en arrière** sans redéployer d'ancien code : `QM_AUDIT_SINK=spool` et
`OTEL_EXPORTER_OTLP_ENDPOINT=` (vide) dans `.env`, puis `./scripts/deploy.sh`.
L'API revient au comportement du lot 18a (spool local seul).

### 9.3 — The trial ledger's statements

(New content, in English.) The API states each row of the trial ledger to the
audit trail, and its last row at each start and every 12 hours, with what
`verify()` answers (`api/app/backtest/statements.py`). quant-platform compares
them and alerts with `qp-trial-ledger`; its runbook (§8, "Trial ledger") says
what each finding means.

| Question | Command |
|---|---|
| Does the ledger verify, was a head stated? | `dc logs app \| grep "trial ledger:"` — nothing = all well; otherwise the first bad row, or why no head was sent |
| How far are the statements safe? | `dc exec app cat /app/data/backtest/trial_ledger.stated.json` |
| Send rows again (`missing_event`, `run_cites_unknown_row`, not in the spool) | `dc exec app python -m api.app.backtest.resend 41 43-45` |

`resend` reads the hashes from the ledger, computes none, and leaves the events
in the spool, which the running API sends within about 30 seconds. After a
**restore of the data volume**, change nothing: the next start states the last
row as it is, and a restore that lost rows is reported.

---

## Opérations courantes

Depuis `~/quant-modeling-prod`. `dc` = `docker compose -f docker-compose.prod.yml`.

| Tâche | Commande |
|---|---|
| **Déployer une mise à jour** | `./scripts/deploy.sh` (fait le `git pull` lui-même) |
| **Tout voir d'un coup** (site, plateforme, data-ingest, assistant) | `./scripts/status.sh` — en continu : `watch -c -n 10 ./scripts/status.sh` |
| Voir l'état | `dc ps` |
| Logs de l'app | `dc logs -f app` |
| Logs du tunnel | `dc --profile tunnel logs -f cloudflared` |
| Santé (local / public) | `curl -s http://127.0.0.1:8091/health` · `curl -s https://quant.tramonihadrien.com/health` |
| Rollback | `git switch --detach <sha-précédent> && ./scripts/deploy.sh` (revenir ensuite : `git switch main`) |
| Redémarrer | `sudo systemctl restart quant-modeling.service` |
| Arrêter (temporaire) | `dc --profile tunnel down` — systemd le relancera au prochain boot ou `start` |
| Changer d'adresse publique | dashboard Cloudflare → tunnel `quant-modeling` → Public Hostname ; puis `dc --profile tunnel up -d` |
| Mettre à jour l'image cloudflared | changer le tag dans `docker-compose.prod.yml`, `./scripts/deploy.sh` |
| Le GPU est-il vu par l'app ? | `curl -s http://127.0.0.1:8091/price/devices` — `gpus` liste les V100 ; vide = pricing sur CPU seulement |

---

## Parallel compilations of the image

The image build runs next to the site, Kafka and the databases. `QM_BUILD_JOBS`
(the `quantmodeling` wheel, default 16) and `QM_BACKTEST_BUILD_JOBS` (the
`quantbacktest` wheel, default 8) are build args of `web/Dockerfile.prod`; the two
wheels can compile at the same time, so their jobs add up. Before 2027-01-02
the first ran 58, one compiler taking 0.6 GiB (median) to 1.7 GiB: memory
pressure stalled Kafka (HadrienT/quant-platform#45). Changing either value
recompiles that wheel once.

## GPU script kernels: compiled with the image, cached on the data volume

(New content, in English as the repository's convention now asks.)

The GPU prices a script with a kernel compiled at run time (about three
seconds each, and a pricing with greeks needs two: the price's and the
adjoint's). A kernel depends on the product's shape, the model and the
library's build only: the product's terms, its dates and the market's
numbers -- the forward curve's number of pillars included since issue #560
-- are data. So the known set is compiled once, **on the CPU, while the
image builds** (issue #560):

1. **Image build** (`web/Dockerfile.prod`, stage `kernel-builder`):
   `python -m api.app.kernel_warmup --compile --arch 70 --out /app/kernels`
   compiles every library product (`api/app/product_library/*.qms`, the
   products of `api/app/page_requests.json`) under each model the Pricing
   page offers and each run the page makes of it, on synthetic inputs with a
   forward curve, in a compile-only process (`QM_KERNEL_COMPILE_ONLY=70`):
   NVRTC and nvJitLink for sm_70, no GPU, no driver, nothing launched. It
   prints `known set for sm_70: N runs, ... K kernels in /app/kernels, S s`
   and the runs that failed (those then compile live). A BuildKit cache
   mount keeps the previous build's kernels, so only the kernels a change
   touched compile again. `QM_KERNEL_COMPILE_JOBS` (build arg, default 4)
   bounds the parallel compilations.
2. **Runtime**: the image's kernels are in `/app/kernels`
   (`QM_KERNEL_BAKED_DIR`, read-only). A kernel the cache on the data volume
   (`/app/data/kernels`, `QM_KERNEL_CACHE_DIR`) lacks is read there before it
   is compiled, and copied into the cache.
3. **At start** (`QM_KERNEL_WARMUP=1`): the kernels the cache holds from an
   older build (the scripts users wrote) are compiled again from the source
   stored with them, on the CPU, each read from `/app/kernels` when the image
   has it, last used first. One that nobody used for 14 days
   (`MAX_AGE_DAYS`) is removed instead, and a rebuilt one keeps its date of
   last use (issue #786: on 2026-12-19 the cache held 3,645 kernels against
   the image's 371, and compiling them all again held one of the container's
   two cores for hours). A request never waits for this rebuild unless its own
   kernel must be compiled, and then for one of the rebuild's compilations at
   most per kernel, after the other requests' (until 2026-12-29 every script on
   the GPU waited, and timed out: 1,596 stale kernels after a deployment). The
   rebuild still keeps one core busy. Nothing is priced and no GPU memory is
   taken. Logs
   `kernel warm-up: N stale kernels rebuilt (...), the image's kernels in
   /app/kernels, S s`.

   **A deployment that does not touch the embedded kernel must leave no stale
   kernel** (issue #1039): the three fingerprints, bytes 8 to 15 of the `.qmk`
   files, stay those of the image before. This prints an image's:

   ```bash
   docker run --rm --entrypoint python IMAGE -c 'import pathlib; print(sorted({p.read_bytes()[8:16].hex() for p in pathlib.Path("/app/kernels").glob("*.qmk")}))'
   ```

   Until 2026-12-29 they changed at each build, with the name of the wheel's
   temporary build directory. The source path counts too; it is always `/app`
   in the image.

4. **Before the swap**: `scripts/deploy.sh` runs
   `python -m api.app.kernel_warmup --compile --page` in the new image
   while the old container keeps serving (only on a swap, `QM_PREWARM=0`
   skips it, `QM_PREWARM_TIMEOUT` bounds it, 20 min by default). It sends
   the Pricing page's own requests (`api/app/page_requests.json`) through
   the pricing service on the default ticker's real market, in a
   compile-only process: every kernel they read and the image lacks is
   compiled on the CPU into the cache, nothing is launched, no GPU memory is
   taken (a run whose kernel is ready is priced again on the CPU on 256
   paths, so that the request's next runs are reached too). This covers what
   the image's synthetic inputs cannot: the service's rewriting of a request
   on the market (a product's signed parts, a smoothed price run, a term at
   0 folded into the script). Measured 2026-12-14: the image's set alone
   left 26 of the page's 219 requests to compile live, 3 to 5 s each on a
   visitor's first pricing; after this pass, none. When the day's surface
   refuses the stochastic-vol calibration, SLV's kernels compile on a
   stand-in and a line gives the reason (issue #934); the site still refuses
   the price. It prints
   `page requests for sm_70: N priced, K runs reached their kernel, F
   failed, S s`.

Nothing prices on the GPUs for the warm-up any more, and the API no longer
prices the page's requests at start nor when a ticker's snapshot changes:
the deployment's GPU warm-up held up to `QM_GPU_POOL_RETAIN_MB` per card for
its own process (11.8 GB of the 32 GB after the reboot of 2026-12-11).
Scripts a user writes, and kernels neither pass covers (the
`QM_OPTION_DATA=legacy` rollback's flat carry, for instance), are compiled
by the request that needs them, a few seconds each.

- The cache directory can be deleted at any time (`rm -rf` inside the
  volume): the image's kernels are read again from `/app/kernels`.
- `QM_KERNEL_CACHE=0` turns the disk cache off (the image's kernels are then
  not read either); `QM_KERNEL_WARMUP=0` the start-up rebuild.
- To compile the known set by hand (on the server, outside Docker):
  `QM_KERNEL_CACHE_DIR=/tmp/kernels python -m api.app.kernel_warmup --compile`,
  with a CUDA build of the module and the GPUs visible: nvJitLink loads the
  driver when one is installed and fails under `CUDA_VISIBLE_DEVICES=`
  (every run then reports it needs no kernel). Nothing is launched.

## Scripting assistant: the Anthropic API key

The chat on `/scripting` calls Claude (`claude-haiku-5-5`) through the
Anthropic API (issue #337); it no longer uses AgenticEnv's `llama-server` or
the `llama-bridge` socket.

- The key is `ANTHROPIC_API_KEY` in `~/quant-modeling-prod/.env`, never in git.
  After changing it: `./scripts/deploy.sh` (or `dc up -d app`).
- Check: `curl -s http://127.0.0.1:8091/api/assistant/status`. `"state":"up"`
  means the key is accepted and the model exists; `"configured":false` means
  no key; otherwise `detail` names the cause (refused key, provider down),
  the full error is in `dc logs app`.
- Cost: about $0.005 per question at worst (≈ 5 000 tokens of system prompt,
  up to three calls when the parser rejects a draft). The visitor quota
  (`QM_ASSISTANT_ANON_DAILY`, `QM_ASSISTANT_ANON_DAILY_TOTAL`) bounds the
  bill; signed-in users are not counted. A monthly spend limit on the
  Anthropic Console is a second fence.
- Rotate the key from the Console if it may have leaked, then redeploy.
- The API account is **prepaid** (Console → Settings → Billing): when the
  credit runs out, a chat fails with a billing error. Visitors only read
  "The assistant is temporarily unavailable."; the API logs an error
  (`assistant: Anthropic API billing error ...`) and the status route
  reports `down` for 10 minutes, then checks again, so `scripts/status.sh`
  shows it red. Fix: buy credit, then wait for the 10 minutes or restart the
  container (`dc restart app`).

## Pricing slots: concurrency, 429 and 408

The API is one uvicorn process in a container of 2 CPUs and 4 GB, so the
pricing routes take a slot before they compute (issue #347). Since #358 the
other heavy routes take one from the same pool (`api/app/compute_slots.py`):
xVA, path simulation and its calibrations, the local-vol surfaces, and the
portfolio's valuation, history, stress test and booking quotes. They get
120 s of computing (the front end's long timeout) instead of 20 s, and stop
at their own checks (between days of a history, between revaluations of a
stress test, before the xVA engine runs). The synchronous backtests
(strategy, script, report, validation, promotion) take a slot too, at most all
but one of them, so that one is left for the other computations: the engine does not stop at a 408,
so a backtest past its 120 s holds its slot to its end. Hedging and option
backtests and VaR keep their task queue (`api/app/tasks.py`).

- `QM_PRICING_SLOTS` (default 3) pricings compute at once. Another waits for
  a slot up to `QM_PRICING_SLOT_WAIT_S` (default 10 s), then gets a **429**
  ("The pricing server is busy"). Script validation takes no slot.
- `QM_PRICING_QUEUE` (default 16) computations wait at once, of which as many
  backtests as may compute. Past it, a 429 after half a second.
- A pricing gets 20 s of computing from when it has its slot, then a
  **408**. Its thread cannot be killed: the 408 sets a flag, and the pricing
  stops at its next check, between two of the runs it chains (precision
  target, price then risks, convergence ladder, bumped greeks). It keeps
  its slot until it has stopped, so an abandoned pricing still counts.
- A precision target plans its runs within what the 20 s leave (90 %), not
  the `time_budget_s` asked, which may go up to 60 s. When the limit stops
  it before its target, the response is a 200 with the value reached and a
  `time_limit_precision` warning ("Not converged").
- A path count that a finished run of the same request (at least 2 s of
  engine time) shows cannot fit in 15 s of engine time is lowered to what
  fits, with a `time_limit_paths` warning naming both counts
  (`api/app/path_budget.py`). It runs no pilot and keeps the cost per request
  in memory, so a restart forgets it. A request never seen is priced as
  asked, and may still end in a 408.
- In Grafana, `qm_pricing_errors_total{code="429"}` and `{code="timeout"}`
  count them. Many 429s with the CPUs idle: raise `QM_PRICING_SLOTS` in
  `.env` and redeploy. A container near its memory limit: lower it.

### Memory: 4 GB and no swap

`memory` and `memswap_limit` are equal in `docker-compose.prod.yml`, which is how
Docker gives a container no swap; change them together. Until 2026-12-31 the
container had 2 GB of memory and, by Docker's default, 2 GB of swap: when a
download filled the system disk, the API waited for its own memory and answered
nothing for seven minutes. The total is unchanged, so no request that passed is
refused. Past 4 GB the kernel kills the process, as it did before, and Docker
restarts the container. To read the use, the peak since the start and the kills:

```bash
docker exec quant-modeling sh -c 'cd /sys/fs/cgroup; head memory.current memory.peak memory.swap.max memory.events'
```

## GPU memory pools: kept while busy, given back when idle

Each card's memory pool keeps what a request freed, for the next one, up to
`QM_GPU_POOL_RETAIN_MB` (production 6144, the library's default 256). A large
request, such as a local-vol adjoint (~4.7 GB of trails), then does not make
the next request pay for releasing and re-allocating that memory (issue #350).
After `QM_GPU_POOL_IDLE_S` (default 30) seconds without a pricing, the API
gives the pools back down to 256 MiB, logging "gpu pools trimmed after ... s
idle". During a burst of pricings the production API may therefore hold up to
6 GiB a card. Development tests on the same cards see that memory as taken,
size their launches smaller and run slower, but they do not fail. A pause of
30 s gives the memory back.

## Paper portfolios of quant-trading

The `/paper` page (administrators only, issue #1075) shows one file that quant-trading
writes, `portfolios.json` (`api/app/paper.py`). `QM_PAPER_DIR` in `.env` is its folder on
the host: the one of `[service] portfolios_file` in quant-trading's `paper.toml`, which
must hold nothing else, since the container sees all of it, read only. Empty, the mount
is `deploy/no-paper-portfolios` and the page says that nothing was written. As below, a
folder that is set must exist, and be readable by others (755, the file 644).

## The exotic desk's report

The `/desk` page shows one file, `desk/report.json` on the volume `qm_data`, written by
`scripts/desk_report.py` (WP 40 section 16). It runs as the Compose service `desk`, in the
image the site runs but outside its container, twice each morning that follows a session: 08:30 and
12:30 New York (`deploy/quant-modeling-desk.timer`).

**Before**: data-ingest must compute the vols of each session by itself (its source
`options-chain-history-iv`, which was run by hand until then), or the report stops at the last
session computed. It must also have computed every session since January 2024. Its DAG starts paused:

```bash
cd ~/data-ingest
docker compose exec airflow-scheduler airflow dags unpause ingest_options_chain_history_iv
```

Installing (once, needs root), after the deployment that brings the service. Each step
runs only if the one before succeeded, so the timer starts only after a first good report.
That first run computes every day since January 2024: allow up to an hour. It can be stopped, and
resumes where it was.

```bash
cd ~/quant-modeling-prod &&
  sudo cp deploy/quant-modeling-desk.{service,timer} /etc/systemd/system/ &&
  sudo systemctl daemon-reload &&
  sudo systemctl start quant-modeling-desk.service &&
  sudo systemctl enable --now quant-modeling-desk.timer
```

Then check: `sudo journalctl -u quant-modeling-desk.service -n 20` ends with "report of <date> written",
and an administrator sees the page. Visitors do not until it is shown from the admin panel.
To undo: `sudo systemctl disable --now quant-modeling-desk.timer`.

| It takes | |
|---|---|
| Processor | 8 cores at most, at the lowest useful priority (`nice 15`): a minute or so each morning, up to an hour the first time |
| Memory | 4 GB at most (the container's limit); no GPU |
| Disk | about 30 kB a day kept in `desk/days`, 25 MB for three years. Not in the backups: it is computed again from the closes |
| Database | read only, four connections at most |

A report that is not renewed says so on the page after four days and a half. A new version of the library that
changes the last day kept, or the last one with an observation date, makes the next run compute
every day again, as long as the first one. To force it: delete the folder `desk/days` of the volume.

## Option history: Postgres tables or Parquet files

The backtests of option strategies (`POST /api/backtest/options`) and
`scripts/pnl_explain_real.py` read data-ingest's end-of-day chains, from one of
two places that hold the same rows (`api/app/option_history.py`):

| `QM_OPTION_HISTORY` in `.env` | Read from |
|---|---|
| empty or `postgres` (default) | `options.chain_history`, `options.chain_history_iv` |
| `files` | the Parquet files of `~/data-ingest/docs/option-parquet.md`, mounted read only at `/data/option-files` |

`QM_OPTION_FILES_DIR` is the folder on the host, data-ingest's `PARQUET_DIR`.
Empty, the mount is `deploy/no-option-files`, an empty folder of this repository:
a site that reads the tables starts whatever becomes of the files. A folder that is
set must exist, as Docker never creates it (`create_host_path: false`: it would be
root's, and data-ingest could not write into it) and refuses to start the container
without it. `deploy.sh` and `restore_data.sh` check this before touching the site
(`scripts/check_option_files.sh`, which can be run alone before a bare `dc up -d`).
The container's user (`quant`, uid 1001) reads the files as "others": they must
keep their usual modes, 644 or 664, and their folders 755 or 775.

**Switching**, once data-ingest's copy is up to date (`ingest parquet-copy status`):

1. `QM_OPTION_HISTORY=files` and `QM_OPTION_FILES_DIR=../data-ingest/data/parquet`
   in `~/quant-modeling-prod/.env`, then `./scripts/deploy.sh`.
2. See that the container reads every month of every source, on the server:

   ```bash
   docker exec -i quant-modeling python - <<'PY'
   from datetime import date
   from api.app import db, option_history as h
   folder = h.files_root()
   assert folder, "QM_OPTION_HISTORY is not files"
   for table in ("chain_history", "chain_history_iv"):
       for source in ("optionsdx", "thetadata"):
           window = (source, "^SPX", date(2008, 1, 1), date.today())
           registry = lambda: db.option_history_registry(table, *window)
           read = h.file_months(folder, table, *window, registry, ["strike"])
           print(table, source, sum(rows.num_rows for _, rows in read), "rows")
   PY
   ```

3. Replay a recorded options run from the admin panel: `reproduced`, since both
   places give the same fingerprint.

**Going back**: empty both settings, deploy again. Possible as long as the two
tables are in Postgres; do not drop them before step 3 has passed.

The load registries (`chain_history_loads`, `chain_history_iv_loads`), the
forwards and the settlements stay in Postgres. A file that is missing, or does not
hold what its registry says, fails the run with a message that says so, and the
file's name is in the logs (`option history files: ...`): run
`ingest parquet-copy copy` in data-ingest. Nothing falls back to the tables. If the
folder itself was deleted and made again, restart the container: its mount still
points to the old one.

## Dépannage

| Symptôme | Piste |
|---|---|
| `https://…` → 502 / 1033 | Le conteneur `app` n'est pas *healthy* ou `cloudflared` ne le joint pas. `docker compose -f docker-compose.prod.yml ps`, puis les logs des deux. |
| Site coupé après un reboot | `./scripts/status.sh`, puis `journalctl -b -u quant-modeling.service`. « Dependency failed » ou « ordering cycle » : voir §5 (`llama-bridge.socket`). Dépannage immédiat : `./scripts/deploy.sh`. |
| `could not select device driver "nvidia"` au `deploy.sh` | Le runtime NVIDIA de Docker manque ou a été désinstallé (voir *Prérequis*). En urgence : retirer le bloc `reservations` de `docker-compose.prod.yml` et redéployer — le site repart sur CPU. |
| Sélecteur GPU grisé sur le site | `curl -s http://127.0.0.1:8091/price/devices` : `gpu_compiled: false` = image construite avec `QM_CUDA=OFF` ; `gpus: []` = conteneur sans accès aux cartes (`dc exec app nvidia-smi` ne doit pas échouer). |
| Boucle de redirection HTTPS | Mode SSL/TLS Cloudflare sur *Flexible* → passer à **Full (strict)**. |
| Page blanche / JS non exécuté | **Rocket Loader** encore activé → Off. Vider le cache Cloudflare (Caching → Purge Everything). |
| Violations CSP dans la console | Une ressource externe s'est glissée dans le build. La CSP interdit toute origine tierce — c'est voulu (blueprint WP 14 §3). |
| CSP violation on an inline script that calls `/cdn-cgi/challenge-platform/` | Cloudflare's JavaScript detections (Bot Fight Mode). The CSP carries a per-response `'nonce-$request_id'` that Cloudflare copies onto the scripts it injects (#511, `web/nginx-security-headers.conf`); check that the response's CSP header still has the nonce and that the page is not cached (`index.html` is `no-store`). Never add `'unsafe-inline'`. |
| `cloudflared` refuse de démarrer | `CLOUDFLARE_TUNNEL_TOKEN` absent/mauvais dans `.env`. Recopie le jeton depuis la page du tunnel (§3.1). |
| `https://…` → erreur 1016 / DNS | l'hôte public n'est pas ajouté dans le tunnel (§3.3), ou le DNS de l'ancien site n'a pas été écrasé. |
| Market en erreur, le reste OK | `data-ingest-postgres` down ou pas sur le réseau `dataplatform`. |
| Logs `audit: Kafka is not taking events` | `quant-platform` arrêtée ou `kafka` absent du réseau `dataplatform`. Rien n'est perdu (spool) ; relancer la plateforme depuis `~/quant-platform-prod`. |
| `deploy.sh` : `.env is missing` | `cp .env.placeholder .env` puis remplir. |
| Le port 8091 est pris | changer `QM_WEB_PORT` dans `.env` (n'importe quel port libre en 127.0.0.1). |
