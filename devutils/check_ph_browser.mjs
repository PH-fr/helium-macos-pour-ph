import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { once } from 'node:events'
import { mkdtemp, rm } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import { setTimeout as pause } from 'node:timers/promises'
import { connectBrowserPipe } from './ph_browser_cdp.mjs'

const binary = resolve(process.argv[2] ?? 'build/src/out/Default/ph.app/Contents/MacOS/Helium')
const expectedVersion = process.argv[3]
const profile = await mkdtemp(join(tmpdir(), 'ph-browser-check-'))
const browser = spawn(binary, [
  '--headless', '--no-first-run', '--allow-chrome-scheme-url', '--remote-debugging-pipe',
  '--disable-background-networking', '--disable-crash-reporter', '--use-mock-keychain',
  '--user-data-dir=' + profile,
  'about:blank',
], { stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] })
let stderr = ''
browser.stderr.on('data', chunk => { stderr = (stderr + chunk).slice(-4000) })
const stopped = once(browser, 'exit').catch(() => undefined)
const homeErrors = []
let homeSession
const send = connectBrowserPipe(browser, event => {
  if (event.sessionId === homeSession && event.method === 'Runtime.exceptionThrown') {
    const error = event.params.exceptionDetails
    homeErrors.push(error.exception?.description ?? error.text)
  }
  if (event.sessionId === homeSession && event.method === 'Log.entryAdded' && event.params.entry.level === 'error') {
    homeErrors.push(event.params.entry.text)
  }
})

async function until(check, label) {
  for (let attempt = 0; attempt < 80; attempt++) {
    try {
      const value = await check()
      if (value) return value
    } catch (error) {
      // A new document can briefly have no renderer context after navigation.
      if (error.message !== 'Cannot find default execution context') {
        throw new Error(label, { cause: error })
      }
    }
    await pause(125)
  }
  throw new Error(label)
}

async function attach(targetId) {
  return (await send('Target.attachToTarget', { targetId, flatten: true })).sessionId
}

async function evaluate(sessionId, expression) {
  const reply = await send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true }, sessionId)
  assert.ok(!reply.exceptionDetails, reply.exceptionDetails?.exception?.description ?? reply.exceptionDetails?.text)
  return reply.result.value
}

try {
  const home = await until(async () => (await send('Target.getTargets')).targetInfos.find(
    target => target.type === 'page' && target.url,
  ), 'Aucun onglet de test ne s’est ouvert.')
  homeSession = await attach(home.targetId)
  if (expectedVersion) {
    const versionPage = await send('Target.createTarget', { url: 'chrome://version/' })
    const versionSession = await attach(versionPage.targetId)
    const version = await until(
      () => evaluate(versionSession, `document.querySelector('#copy-content-helium > span')?.textContent.trim()`),
      'La page de version ne s’est pas chargée.',
    )
    assert.equal(version, expectedVersion)
    console.log(`Version affichée par le navigateur vérifiée (${version}).`)
    await send('Target.closeTarget', { targetId: versionPage.targetId })
  }
  await send('Runtime.enable', {}, homeSession)
  await send('Log.enable', {}, homeSession)
  const navigation = await send('Page.navigate', { url: 'ph://home/' }, homeSession)
  assert.ok(!navigation.errorText, navigation.errorText)
  await until(() => evaluate(homeSession, `document.querySelector('[role=status]')?.textContent.includes('Cet appareil doit être activé')`),
    'L’accueil n’a pas présenté l’état de l’appareil.')
  assert.equal(await evaluate(homeSession, 'location.origin'), 'chrome://ph-home')

  // Deliver a renderer-only fixture over the same WebUI event used by the verified native cache.
  const fixture = {
    status: 'ready', version: 1, pharmacy: { id: '1', name: 'Pharmacie de test' }, groups: [],
    dashboard: {
      theme: {},
      pages: [{ id: 'accueil', title: 'Accueil', items: [{
        id: 'raccourcis', title: 'Raccourcis', type: 'shortcuts', size: 2, height: 1,
        links: [{ id: 'aide', name: 'Aide professionnelle', description: null, url: 'https://ph.fr/aide' }],
      }] }],
      announcements: [{
        id: 'ouverture', title: 'Ouverture du portail', body: 'Information pour l’officine.',
        issuer: 'ph.fr', importance: 'important', starts_at: '2020-01-01T00:00:00Z', ends_at: null,
        url: 'https://ph.fr/aide',
      }],
    },
  }
  await evaluate(homeSession, `cr.webUIListenerCallback('ph-home-state', ${JSON.stringify(fixture)})`)
  await until(() => evaluate(homeSession, `(() => {
    const header = document.querySelector('header.topbar');
    const search = header?.querySelector('[role="search"]');
    const account = header?.querySelector('[aria-label="Mon compte"]');
    const indicator = header?.querySelector('[aria-label="Configuration à jour"]');
    const announcement = document.querySelector('[data-widget-type="announcement"]');
    return !!search && !!indicator && account?.textContent.includes('Pharmacie de test')
      && search.getBoundingClientRect().right <= account.getBoundingClientRect().left
      && account.getBoundingClientRect().right <= indicator.getBoundingClientRect().left
      && !header.querySelector('time')
      && !document.body.innerText.includes('Configuration publiée')
      && announcement?.textContent.includes('Ouverture du portail')
      && [...document.links].some(link => link.textContent.includes('Aide professionnelle') && link.href === 'https://ph.fr/aide');
  })()`), 'Le bandeau ou les blocs publiés de l’accueil sont incomplets.')
  const indicatorCenter = await evaluate(homeSession, `(() => {
    const rect = document.querySelector('[aria-label="Configuration à jour"]').getBoundingClientRect();
    return { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 };
  })()`)
  await send('Input.dispatchMouseEvent', { type: 'mouseMoved', ...indicatorCenter }, homeSession)
  await until(() => evaluate(homeSession, `[...document.querySelectorAll('[data-slot="text"]')]
    .some(element => element.textContent === 'Configuration à jour' && element.getBoundingClientRect().height > 0)`),
    'L’infobulle de configuration ne s’est pas affichée.')
  await evaluate(homeSession, `cr.webUIListenerCallback('ph-home-state', {status:'expired'})`)
  await until(() => evaluate(homeSession, `document.querySelector('[role=status]')?.textContent.includes('a expiré')
    && !document.body.innerText.includes('Pharmacie de test')`), 'Un contenu expiré est resté visible.')
  assert.deepEqual(homeErrors, [])
  assert.equal(await evaluate(homeSession, `fetch('data:text/plain,probe').then(() => true, () => false)`), false)

  const page = await send('Target.createTarget', { url: 'data:text/html,<title>Onglet ordinaire</title><main>Test local</main>' })
  const pageSession = await attach(page.targetId)
  await until(() => evaluate(pageSession, `document.title === 'Onglet ordinaire'`), 'L’onglet ordinaire ne s’est pas ouvert.')
  const isolation = await evaluate(pageSession, `(async () => {
    const resources = await Promise.all(['chrome://activation/activation.js', 'chrome://ph-home/home.js', 'ph://home/home.js']
      .map(url => fetch(url).then(() => true, () => false)));
    return { chromeSend: typeof globalThis.chrome?.send, webUiCallback: typeof globalThis.cr?.webUIListenerCallback, resources };
  })()`)
  assert.deepEqual(isolation, { chromeSend: 'undefined', webUiCallback: 'undefined', resources: [false, false, false] })

  const privateContext = await send('Target.createBrowserContext')
  const privatePage = await send('Target.createTarget', { url: 'ph://home/', browserContextId: privateContext.browserContextId })
  const privateSession = await attach(privatePage.targetId)
  await until(() => evaluate(privateSession, `document.readyState === 'complete' && location.href !== 'about:blank'`),
    'Le contrôle de la navigation privée n’a pas chargé de document.')
  assert.equal(await evaluate(privateSession, `typeof globalThis.chrome?.send`), 'undefined')
  assert.equal(await evaluate(privateSession, `!!document.querySelector('#ph-home')`), false)
  await send('Target.disposeBrowserContext', privateContext)

  await send('Page.navigate', { url: 'chrome://ph-home/' }, homeSession)
  await until(() => evaluate(homeSession, `document.querySelector('[role=status]')?.textContent.includes('Cet appareil doit être activé')`),
    'L’adresse historique de l’accueil ne charge plus le portail.')

  await send('Page.navigate', { url: 'chrome://newtab/' }, homeSession)
  await until(async () => (await send('Target.getTargets')).targetInfos.find(
    target => target.targetId === home.targetId && target.url === 'chrome://newtab/',
  ), 'La navigation ordinaire n’a pas ouvert le nouvel onglet.')
  console.log('Accueil, expiration, navigation ordinaire et isolement des WebUI vérifiés.')
} catch (error) {
  console.error(error)
  if (stderr) console.error(stderr)
  process.exitCode = 1
} finally {
  if (browser.exitCode === null) {
    browser.kill()
    await Promise.race([stopped, pause(2000)])
  }
  await rm(profile, { recursive: true, force: true })
}
