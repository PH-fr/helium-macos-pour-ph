import {addWebUiListener} from 'chrome://resources/js/cr.js';

const element = id => document.getElementById(id);
const screens = ['activation', 'otp', 'preparing', 'ready', 'revoked'];
const messages = {
  invalid_code: 'Le code d’activation est invalide ou expiré.',
  invalid_otp: 'Ce code de vérification est incorrect ou n’est plus valide.',
  otp_expired: 'Le code de vérification a expiré. Demandez un nouveau SMS.',
  session_expired: 'Cette vérification n’est plus disponible. Saisissez de nouveau votre code d’activation.',
  sms_unconfirmed: 'L’envoi du SMS n’a pas pu être confirmé. Si vous avez reçu un code, vous pouvez le saisir.',
  rate_limited: 'Attendez le délai indiqué avant de réessayer.',
  keychain_not_configured: 'Cette version du navigateur pH ne permet pas l’activation. Installez une version pH signée et configurée pour l’activation.',
  key_unavailable: 'Le trousseau de cet appareil est indisponible. Vérifiez que votre session système est déverrouillée.',
  connection: 'Connexion à ph.fr indisponible. Vérifiez votre réseau et réessayez.',
  service_unavailable: 'Le service d’activation est temporairement indisponible.',
};

let current = 'activation';
let busy = false;
let resendAt = 0;
let lastSeconds = null;

function renderCountdown() {
  const seconds = Math.max(0, Math.ceil((resendAt - performance.now()) / 1000));
  element('activate').disabled = busy || (current === 'activation' && seconds > 0);
  element('resend').disabled = busy || seconds > 0;
  if (seconds !== lastSeconds) {
    element('activation-delay').textContent = seconds ? `Réessayez dans ${seconds} s.` : '';
    element('activation-delay').hidden = !seconds;
    element('resend-delay').textContent = seconds ? `Nouveau SMS dans ${seconds} s.` : '';
    lastSeconds = seconds;
  }
}

function render(state) {
  if (!screens.includes(state.screen)) return;
  document.documentElement.dataset.localActivation = String(state.local === true);
  const changed = current !== state.screen;
  current = state.screen;
  busy = Boolean(state.busy);
  resendAt = performance.now() + 1000 * (state.resendSeconds ?? 0);
  for (const screen of screens) element(screen).hidden = screen !== current;
  const suffix = state.suffix || '';
  element('demo-mode').hidden = !state.demo;
  element('otp-help').hidden = Boolean(state.demo);
  element('demo-otp-help').hidden = !state.demo;
  element('masked-phone').textContent = suffix.replace(/([0-9]{2})([0-9]{2})/, '$1 $2');
  element('verify').disabled = busy;
  element('continue').hidden = current === 'ready';
  element('activation-progress').textContent = state.registered ?
      'Appareil activé.' : 'Vérification de l’activation de votre appareil.';
  element('retry').hidden = busy || !state.error;
  element('recover-key').hidden = busy || state.error !== 'key_unavailable';
  element('feedback').textContent = messages[state.error] || '';
  element('feedback').hidden = !element('feedback').textContent;
  element('pharmacy').textContent = state.pharmacy || '';
  element('organization').hidden = !state.pharmacy;
  element('groups').replaceChildren(...(state.groups || []).map(name => {
    const item = document.createElement('li');
    item.textContent = name;
    return item;
  }));
  if (changed) {
    element('otp-code').value = '';
    if (current !== 'activation') element('activation-code').value = '';
    element(`${current}-title`).focus();
  }
  renderCountdown();
}

element('activation-form').addEventListener('submit', event => {
  event.preventDefault();
  chrome.send('phActivationBegin', [element('activation-code').value.trim()]);
});
element('otp-code').addEventListener('input', event => {
  event.target.value = event.target.value.replace(/[^0-9]/g, '').slice(0, 6);
});
element('otp-form').addEventListener('submit', event => {
  event.preventDefault();
  const input = element('otp-code');
  chrome.send('phActivationVerify', [input.value]);
  input.value = '';
});
for (const [id, message] of [
  ['resend', 'phActivationResend'], ['retry', 'phActivationRetry'],
  ['recover-key', 'phActivationReset'], ['reactivate', 'phActivationReset'],
  ['open-space', 'phActivationOpen'],
]) {
  element(id).addEventListener('click', () => chrome.send(message));
}
addWebUiListener('ph-activation-state', render);
chrome.send('phActivationState');
const timer = setInterval(renderCountdown, 500);
window.addEventListener('pagehide', () => {
  clearInterval(timer);
  element('activation-code').value = '';
  element('otp-code').value = '';
}, {once: true});
