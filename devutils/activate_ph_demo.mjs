import { execFileSync, spawn } from 'node:child_process'
import { once } from 'node:events'
import { createWriteStream, realpathSync } from 'node:fs'
import { X509Certificate } from 'node:crypto'
import { access, mkdir, readFile, rename, writeFile } from 'node:fs/promises'
import { join } from 'node:path'
import { pathToFileURL } from 'node:url'
import { setTimeout as pause } from 'node:timers/promises'
import { connectBrowserPipe } from './ph_browser_cdp.mjs'

const [binary, phSource, workspacePath, pharmacy, cyberMode] = process.argv.slice(2)
const workspace = realpathSync(workspacePath)
const router = join(phSource, 'tests/Integration/vaultwarden/browser-demo.php')
const profile = join(workspace, `demo-${pharmacy}-team`)
const backend = join(workspace, 'backend')
const log = join(workspace, 'server.log')
const env = { ...process.env, PH_BROWSER_DEMO_STATE_DIR: backend, PH_CYBER_DEMO: cyberMode ?? '' }
const activationUrl = 'chrome://activation/'
const homeUrl = 'chrome://ph-home/'
const readinessUrl = 'http://127.0.0.1:8766/_vaultwarden_browser_demo'
let server
let browser
const fixtures = []

function php(...args) {
  try {
    return execFileSync('php', [router, ...args], { env, encoding: 'utf8' }).trim()
  } catch {
    throw new Error(`La commande ph.fr de test « ${args[0]} » a échoué.`)
  }
}

async function until(check, error, timeout = 30000) {
  const end = Date.now() + timeout
  while (Date.now() < end) {
    const result = await check()
    if (result) return result
    await pause(150)
  }
  throw new Error(error)
}

async function runningRoot() {
  try {
    const response = await fetch(readinessUrl, { signal: AbortSignal.timeout(800) })
    return response.ok ? (await response.text()).trim() : ''
  } catch {
    return ''
  }
}

function stop() {
  browser?.kill()
  server?.kill()
  for (const fixture of fixtures) {
    fixture.close()
    fixture.closeAllConnections()
  }
}

for (const signal of ['SIGINT', 'SIGTERM']) {
  process.once(signal, () => {
    stop()
    process.exitCode = signal === 'SIGINT' ? 130 : 143
  })
}

async function updatePreferences(file, update) {
  let prefs
  try {
    prefs = JSON.parse(await readFile(file, 'utf8'))
  } catch (error) {
    if (error.code !== 'ENOENT') throw error
    prefs = {}
  }
  update(prefs)
  const pending = file + '.ph-cyber-demo'
  await writeFile(pending, JSON.stringify(prefs), { mode: 0o600 })
  await rename(pending, file)
}

async function startCyberLab() {
  const { createFixtures } = await import(pathToFileURL(join(phSource, 'tests/Integration/cyber-demo/fixtures.mjs')))
  const key = join(workspace, 'tls-key.pem')
  const cert = join(workspace, 'tls.pem')
  const names = ['127.0.0.1', '*.ph-fixtures.test', '*.ph-files.test', '*.ph-risk-files.test']
  try {
    const certificate = new X509Certificate(await readFile(cert))
    if (Date.parse(certificate.validTo) < Date.now() ||
        !certificate.checkIP('127.0.0.1') ||
        !names.slice(1).every(name => certificate.checkHost('check.' + name.slice(2)))) {
      throw new Error('Certificat expiré ou incomplet')
    }
    await access(key)
  } catch {
    execFileSync('mkcert', ['-key-file', key, '-cert-file', cert, ...names], { stdio: 'inherit' })
  }
  try {
    execFileSync('/usr/bin/security', ['verify-cert', '-q', '-L', '-p', 'ssl', '-n', '127.0.0.1', '-c', cert])
  } catch {
    throw new Error('Le certificat local est indisponible sur ce Mac. Installez l’autorité mkcert avec mkcert -install.')
  }
  const css = await readFile(new URL('../build/src/components/ph_activation/resources/home.css', import.meta.url))
    .catch(error => {
      if (error.code !== 'ENOENT') throw error
      return ''
    })
  for (const [fixture, port] of createFixtures({ key: await readFile(key), cert: await readFile(cert), css })) {
    fixture.listen(port, '127.0.0.1')
    await once(fixture, 'listening')
    fixtures.push(fixture)
  }
  const downloads = join(workspace, 'downloads')
  await mkdir(downloads, { recursive: true, mode: 0o700 })
  await updatePreferences(join(profile, 'Local State'), prefs => {
    prefs.dns_over_https = { mode: 'secure', templates: 'https://127.0.0.1:8768/dns-query{?dns}' }
  })
  const defaultProfile = join(profile, 'Default')
  await mkdir(defaultProfile, { recursive: true, mode: 0o700 })
  await updatePreferences(join(defaultProfile, 'Preferences'), prefs => {
    prefs.side_panel = { ...prefs.side_panel, is_right_aligned: true }
    prefs.https_only_mode_enabled = true
    prefs.download = { ...prefs.download, default_directory: downloads, prompt_for_download: false }
  })
}

async function webAssetsAvailable() {
  try {
    await access(join(phSource, 'public/build/manifest.json'))
    return true
  } catch {
    return false
  }
}

async function waitForGhostery(send) {
  const { targetId } = await send('Target.createTarget', {
    url: 'chrome-extension://gachnfhfheonlkffccfmjgfcolgclbkf/pages/panel/index.html',
  })
  try {
    const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true })
    await until(async () => {
      const result = await send('Runtime.evaluate', {
        expression: 'chrome.declarativeNetRequest?.getEnabledRulesets()',
        awaitPromise: true, returnByValue: true,
      }, sessionId)
      const rules = result.result?.value ?? []
      return rules.includes('ads') && rules.includes('tracking')
    }, 'Ghostery n’a pas activé les règles de publicité et de suivi.', 8000)
  } finally {
    await send('Target.closeTarget', { targetId })
  }
}

async function startLiveDemo() {
  browser = spawn(binary, [
    '--disable-background-networking', '--use-mock-keychain', '--no-first-run',
    '--disable-features=DialMediaRouteProvider', '--remote-debugging-pipe',
    '--user-data-dir=' + profile, '--ph-cyber-demo=live', '--ph-ghostery-lab',
    'about:blank',
  ], { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] })
  const exited = once(browser, 'exit')
  await Promise.race([
    waitForGhostery(connectBrowserPipe(browser)).catch(error => console.error(error.message)),
    exited,
  ])
  const [status] = await exited
  process.exitCode = status ?? 1
}

try {
  await access(binary).catch(() => { throw new Error('Compilez d’abord ph avec he build.') })
  await access(router).catch(() => { throw new Error('Vérifiez le chemin de ph.fr (PH_DASHBOARD_SOURCE_DIR).') })
  await mkdir(profile, { recursive: true, mode: 0o700 })
  if (cyberMode === 'live') {
    await startLiveDemo()
    process.exit()
  }
  if (cyberMode === 'local') await startCyberLab()
  const manager = cyberMode === 'local' && await webAssetsAvailable()
  php('prepare')
  const root = php('root')
  if (!/^[\w-]{43}$/.test(root)) throw new Error('Clé de démonstration invalide.')
  if (await runningRoot() !== root) {
    const output = createWriteStream(log, { flags: 'a', mode: 0o600 })
    server = spawn('php', ['-S', '127.0.0.1:8766', '-t', join(phSource, 'public'), router], { env, stdio: ['ignore', 'pipe', 'pipe'] })
    server.stdout.pipe(output, { end: false })
    server.stderr.pipe(output, { end: false })
    server.on('close', () => output.end())
    await until(async () => {
      if (server.exitCode !== null || server.signalCode !== null) {
        throw new Error(`Le serveur de test ne peut pas ouvrir le port local 8766. Consultez ${log}.`)
      }
      return await runningRoot() === root
    }, `Le serveur de test ne répond pas. Consultez ${log}.`)
  }

  browser = spawn(binary, [
    '--disable-background-networking', '--use-mock-keychain',
    '--disable-features=DialMediaRouteProvider', '--remote-debugging-pipe',
    '--user-data-dir=' + profile, '--ph-activation-demo=' + root,
    ...(cyberMode === 'local' ? ['--ph-cyber-demo=local', '--ph-ghostery-lab', '--no-proxy-server'] : []),
    ...(manager ? ['--ph-cyber-demo-manager'] : []),
    ...(cyberMode === 'local' && process.env.PH_CYBER_DEMO_VAULT === '1' ? ['--ph-cyber-demo-vault'] : []),
    ...(cyberMode === 'local' ? [activationUrl] : []),
  ], { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] })
  const exited = once(browser, 'exit')
  const send = connectBrowserPipe(browser)

  await Promise.race([
    activate(send),
    exited.then(() => { throw new Error('Le navigateur de test s’est fermé pendant l’activation.') }),
  ])
  if (cyberMode === 'local') {
    await Promise.race([
      waitForGhostery(send).catch(error => console.error(error.message)),
      exited.then(() => { throw new Error('Le navigateur de test s’est fermé pendant la préparation de Ghostery.') }),
    ])
  }
  console.log(cyberMode === 'local'
    ? 'Officine de test activée. Ouvrez « Démo cybersécurité » dans la barre d’outils.'
    : 'Officine de test activée. La barre latérale et le catalogue sont disponibles.')
  console.log('Quittez la fenêtre de test avec ⌘Q pour arrêter le serveur local.')
  await exited
} catch (error) {
  if (!process.exitCode) console.error(error.message)
  process.exitCode ||= 1
} finally {
  stop()
}

async function activate(send) {
  function isPage(page, url) {
    return page.type === 'page' && page.url.replace(/^ph:/u, 'chrome:') === url
  }
  async function activationTargets() {
    return (await send('Target.getTargets')).targetInfos
  }
  let target = (await activationTargets()).find(page => isPage(page, activationUrl) || isPage(page, homeUrl))
  if (!target && cyberMode === 'local') {
    target = await send('Target.createTarget', { url: activationUrl })
  }
  target ??= await until(async () => (await activationTargets()).find(
    page => isPage(page, activationUrl) || isPage(page, homeUrl),
  ), 'La page d’activation ou l’accueil ph ne s’est pas ouvert.')
  if (isPage(target, homeUrl)) {
    await waitForServices()
    return
  }
  const { sessionId } = await send('Target.attachToTarget', { targetId: target.targetId, flatten: true })
  async function evaluate(expression) {
    const reply = await send('Runtime.evaluate', { expression, returnByValue: true }, sessionId)
    if (reply.exceptionDetails) throw new Error('La page d’activation ne répond pas.')
    return reply.result.value
  }
  const status = () => evaluate(`(() => {
    if (document.getElementById('demo-mode')?.hidden !== false) return null;
    return ['activation', 'otp', 'preparing', 'ready', 'revoked'].find(
      id => document.getElementById(id)?.hidden === false);
  })()`)
  const click = id => evaluate(`document.getElementById(${JSON.stringify(id)}).click()`)
  const waitForScreen = screen => until(async () => {
    const error = await evaluate("document.getElementById('feedback')?.textContent")
    if (error) throw new Error(error)
    return await status() === screen
  }, 'Le parcours de test n’a pas atteint l’écran attendu.')
  const submit = (field, form, value) => evaluate(`(() => {
    document.getElementById(${JSON.stringify(field)}).value = ${JSON.stringify(value)};
    document.getElementById(${JSON.stringify(form)}).requestSubmit();
  })()`)

  let screen = await until(status, 'Le profil de test n’a pas ouvert le mode démo.')
  if (screen === 'revoked') {
    await click('reactivate')
    await waitForScreen('activation')
    screen = 'activation'
  }
  if (screen === 'activation') {
    const code = php('code', pharmacy)
    if (!/^\d{4}-[A-Z]{2}-\d{2}$/.test(code)) throw new Error('Code d’activation de test invalide.')
    await submit('activation-code', 'activation-form', code)
    await waitForScreen('otp')
    screen = 'otp'
  }
  if (screen === 'otp') {
    const otp = php('sms').match(/Votre code de validation est (\d{6})\./u)?.[1]
    if (!otp) throw new Error('Le SMS de test ne contient pas de code.')
    await submit('otp-code', 'otp-form', otp)
  }

  await waitForScreen('ready')
  await waitForServices()
  await click('open-space')
  await until(async () => (await send('Target.getTargets')).targetInfos.some(
    page => isPage(page, homeUrl),
  ), 'L’accueil ph ne s’est pas ouvert.')
}

async function waitForServices() {
  await until(async () => {
    try {
      const { ph } = JSON.parse(await readFile(join(profile, 'Local State'), 'utf8'))
      const cached = ph?.demo_sidebar
      return cached?.installation === ph?.activation?.demo_installation?.id &&
        cached?.data?.services?.length > 0
    } catch {
      return false
    }
  }, 'Le profil est activé, mais les services de la barre latérale ne sont pas arrivés.')
}
