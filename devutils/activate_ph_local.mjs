import { execFileSync, spawn } from 'node:child_process'
import { once } from 'node:events'
import { createWriteStream } from 'node:fs'
import { mkdir, readFile } from 'node:fs/promises'
import { join } from 'node:path'
import { createInterface } from 'node:readline'
import { Writable } from 'node:stream'
import { setTimeout as pause } from 'node:timers/promises'
import { connectBrowserPipe } from './ph_browser_cdp.mjs'

const [binary, project, workspace, ...browserArgs] = process.argv.slice(2)
const address = '127.0.0.1:8000'
const origin = `http://${address}`
const profile = join(workspace, 'ph-local')
const log = join(workspace, 'server.log')
const homeUrl = 'chrome://ph-home/'
const isHome = url => /^(?:chrome|ph):\/\/(?:home|ph-home)\/$/.test(url)

function php(...args) {
  return execFileSync('php', args, { cwd: project, encoding: 'utf8' }).trim()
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

async function readCode() {
  if (process.stdin.isTTY) process.stderr.write('Code d’activation de l’officine locale (saisie masquée) : ')
  const silent = new Writable({ write(_chunk, _encoding, done) { done() } })
  const lines = createInterface({ input: process.stdin, output: silent, terminal: !!process.stdin.isTTY })
  try {
    for await (const line of lines) {
      const code = line.trim().toUpperCase()
      if (!/^\d{4}-[A-Z]{2}-\d{2}$/.test(code)) throw new Error('Le code d’activation est invalide.')
      return code
    }
    throw new Error('Un code d’activation de l’officine est nécessaire au premier lancement.')
  } finally {
    lines.close()
    if (process.stdin.isTTY) process.stderr.write('\n')
  }
}

async function openHome(send, usesSimulatedSms) {
  const activationUrl = 'chrome://activation/'
  const page = await until(async () => {
    const tabs = (await send('Target.getTargets')).targetInfos.filter(target => target.type === 'page' && target.url)
    const relevant = tabs.find(target => isHome(target.url) || /^(?:chrome|ph):\/\/activation\/$/.test(target.url))
      ?? tabs.find(target => target.url.startsWith(`${origin}/`))
    if (relevant || tabs.length === 0) return relevant
    return { ...await send('Target.createTarget', { url: activationUrl }), url: activationUrl }
  }, 'La page d’activation ou l’accueil ph ne s’est pas ouvert.')
  const { sessionId } = await send('Target.attachToTarget', { targetId: page.targetId, flatten: true })
  const evaluate = async expression => {
    const reply = await send('Runtime.evaluate', { expression, returnByValue: true }, sessionId)
    if (reply.exceptionDetails) throw new Error('La page d’activation ne répond pas.')
    return reply.result.value
  }

  if (page.url.includes('://activation/')) {
    const screen = () => evaluate(`(() => {
      if (document.documentElement?.dataset.localActivation !== 'true') return null;
      return ['activation', 'otp', 'ready', 'revoked'].find(id => document.getElementById(id)?.hidden === false);
    })()`)
    const waitFor = expected => until(async () => {
      const error = await evaluate("document.getElementById('feedback')?.textContent")
      if (error) throw new Error(error)
      return await screen() === expected
    }, 'L’activation locale n’a pas atteint l’étape attendue.')
    const submit = (field, form, value) => evaluate(`(() => {
      document.getElementById(${JSON.stringify(field)}).value = ${JSON.stringify(value)};
      document.getElementById(${JSON.stringify(form)}).requestSubmit();
    })()`)

    let step = await until(screen, 'Le bundle doit être compilé avec ph_activation_enable_local=true.')
    if (step !== 'ready' && !usesSimulatedSms) {
      throw new Error('Activez BROWSER_SMS_TRANSPORT=test dans le .env local pour enregistrer l’appareil sans recevoir de SMS.')
    }
    if (step === 'revoked') {
      await evaluate("document.getElementById('reactivate').click()")
      await waitFor('activation')
      step = 'activation'
    }
    if (step === 'activation') {
      await submit('activation-code', 'activation-form', await readCode())
      await waitFor('otp')
      step = 'otp'
    }
    if (step === 'otp') {
      const otp = php('artisan', 'browser:read-test-sms').match(/Votre code de validation est (\d{6})\./u)?.[1]
      if (!otp) throw new Error('Le transport local n’a pas fourni le code de validation.')
      await submit('otp-code', 'otp-form', otp)
    }
    await waitFor('ready')
  }

  if (!isHome(page.url)) {
    await send('Page.navigate', { url: homeUrl }, sessionId)
  }
  await send('Target.activateTarget', { targetId: page.targetId })
}

let server
let browser
function stop() {
  browser?.kill()
  server?.kill()
}

async function localServerReady() {
  return fetch(`${origin}/connexion`, { redirect: 'manual', signal: AbortSignal.timeout(1500) })
    .then(response => response.ok).catch(() => false)
}

async function startLocalServer() {
  if (await localServerReady()) return

  const output = createWriteStream(log, { flags: 'a', mode: 0o600 })
  const router = join(project, 'vendor/laravel/framework/src/Illuminate/Foundation/resources/server.php')
  server = spawn('php', ['-S', address, router], { cwd: join(project, 'public'), stdio: ['ignore', 'pipe', 'pipe'] })
  server.stdout.pipe(output, { end: false })
  server.stderr.pipe(output, { end: false })
  server.on('close', () => output.end())
  let listening = false
  server.stderr.on('data', chunk => { if (chunk.includes('Development Server')) listening = true })
  await until(() => {
    if (server.exitCode !== null) throw new Error(`L’API locale ne peut pas écouter sur ${address}. Consultez ${log}.`)
    return listening && localServerReady()
  }, `L’API locale ne répond pas. Consultez ${log}.`, 10000)
}

process.once('SIGINT', stop)
process.once('SIGTERM', stop)

try {
  await mkdir(profile, { recursive: true, mode: 0o700 })
  const state = JSON.parse(await readFile(join(profile, 'Local State'), 'utf8').catch(error => {
    if (error.code === 'ENOENT') return '{}'
    throw error
  }))
  const enrolled = state.ph?.activation?.installation?.status === 2
  const { root, usesSimulatedSms } = JSON.parse(php('-r', `
    require 'vendor/autoload.php';
    $app = require 'bootstrap/app.php';
    $app->make(Illuminate\\Contracts\\Console\\Kernel::class)->bootstrap();
    try {
      $db = $app['db']->connection();
      $host = $db->getConfig('host');
      if (!$app->environment('local') || $db->getDriverName() !== 'pgsql'
          || !is_string($host) || (!in_array($host, ['127.0.0.1', 'localhost', '::1'], true) && !str_starts_with($host, '/'))
          || rtrim((string) config('browser_devices.origin'), '/') !== 'http://127.0.0.1:8000'
          || !config('browser_devices.activation_key')) {
        throw new RuntimeException();
      }
      if ($argv[1] === 'new') $db->select('SELECT 1');
    } catch (Throwable) {
      fwrite(STDERR, "Configurer ph.fr en local avec PostgreSQL, BROWSER_DEVICE_ORIGIN=http://127.0.0.1:8000 et sa clé d’activation.\\n");
      exit(1);
    }
    $root = (string) config('browser_devices.configuration_root');
    if (!App\\Browser\\Configuration\\ConfigurationKeys::decode($root, 32)) {
      fwrite(STDERR, "Configurer BROWSER_CONFIGURATION_ROOT et la signature du portail dans le .env local de ph.fr.\\n");
      exit(1);
    }
    echo json_encode(['root' => $root, 'usesSimulatedSms' => config('browser_devices.sms') === 'test'], JSON_THROW_ON_ERROR);
  `, enrolled ? 'enrolled' : 'new'))

  try {
    await startLocalServer()
    const initialized = php('artisan', 'browser:initialize-local-home')
    if (initialized) console.log(initialized)
  } catch (error) {
    if (!enrolled) throw error
    console.error(error.message)
  }

  browser = spawn(binary, [...browserArgs, '--user-data-dir=' + profile, '--ph-activation-local',
    '--ph-activation-local-root=' + root,
    '--disable-features=DialMediaRouteProvider', '--remote-debugging-pipe'],
  { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] })
  const exited = once(browser, 'exit')
  await Promise.race([openHome(connectBrowserPipe(browser), usesSimulatedSms), exited.then(() => {
    throw new Error('Le navigateur s’est fermé pendant l’activation locale.')
  })])
  console.log('L’accueil embarqué de pH est ouvert.')
  await exited
} catch (error) {
  console.error(error.message)
  process.exitCode = 1
} finally {
  stop()
}
