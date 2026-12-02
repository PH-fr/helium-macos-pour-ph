import { execFileSync, spawn } from 'node:child_process'
import { once } from 'node:events'
import { createWriteStream } from 'node:fs'
import { access, mkdir, readFile } from 'node:fs/promises'
import { join } from 'node:path'
import { setTimeout as pause } from 'node:timers/promises'
import { connectBrowserPipe } from './ph_browser_cdp.mjs'

const [binary, phSource, workspace, pharmacy] = process.argv.slice(2)
const router = join(phSource, 'tests/Integration/vaultwarden/browser-demo.php')
const profile = join(workspace, `demo-${pharmacy}-team`)
const backend = join(workspace, 'backend')
const log = join(workspace, 'server.log')
const env = { ...process.env, PH_BROWSER_DEMO_STATE_DIR: backend }
const activationUrl = 'chrome://activation/'
const homeUrl = 'chrome://ph-home/'
const readinessUrl = 'http://127.0.0.1:8766/_vaultwarden_browser_demo'
let server
let browser

function php(...args) {
  try {
    return execFileSync('php', [router, ...args], { env, encoding: 'utf8' }).trim()
  } catch {
    throw new Error(`La commande ph.fr de test « ${args[0]} » a échoué.`)
  }
}

async function until(check, error) {
  const end = Date.now() + 30000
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
}

for (const signal of ['SIGINT', 'SIGTERM']) {
  process.once(signal, () => {
    stop()
    process.exitCode = signal === 'SIGINT' ? 130 : 143
  })
}

try {
  await access(binary).catch(() => { throw new Error('Compilez d’abord ph avec he build.') })
  await access(router).catch(() => { throw new Error('Vérifiez le chemin de ph.fr (PH_DASHBOARD_SOURCE_DIR).') })
  await mkdir(profile, { recursive: true, mode: 0o700 })
  php('prepare')
  const root = php('root')
  if (!/^[\w-]{43}$/.test(root)) throw new Error('Clé de démonstration invalide.')
  if (await runningRoot() !== root) {
    const output = createWriteStream(log, { flags: 'a', mode: 0o600 })
    server = spawn('php', ['-S', '127.0.0.1:8766', router], { env, stdio: ['ignore', 'pipe', 'pipe'] })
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
  ], { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] })
  const exited = once(browser, 'exit')
  const send = connectBrowserPipe(browser)

  await Promise.race([
    activate(send),
    exited.then(() => { throw new Error('Le navigateur de test s’est fermé pendant l’activation.') }),
  ])
  console.log('Officine de test activée. La barre latérale et le catalogue sont disponibles.')
  console.log('Quittez la fenêtre de test avec ⌘Q pour arrêter le serveur local.')
  await exited
} catch (error) {
  if (!process.exitCode) console.error(error.message)
  process.exitCode ||= 1
} finally {
  stop()
}

async function activate(send) {
  const target = await until(async () => (await send('Target.getTargets')).targetInfos.find(
    page => page.type === 'page' && (page.url === activationUrl || page.url === homeUrl),
  ), 'La page d’activation ou l’accueil ph ne s’est pas ouvert.')
  if (target.url === homeUrl) {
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
    page => page.type === 'page' && page.url === homeUrl,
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
