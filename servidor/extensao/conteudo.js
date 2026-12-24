/* conteudo.js — roda em toda página (e iframe) do Firefox do servidor do Brisa Tela Remota.
 * 1. Vídeo leve: o tablet mostra a tela em ~800x480, então nada de decodificar 4K/1080p/60 q/s no servidor.
 *    Os sites (YouTube e afins) perguntam ao navegador o que ele "suporta" antes de escolher a qualidade:
 *    MediaSource.isTypeSupported() e navigator.mediaCapabilities.decodingInfo(). Aqui eles passam a dizer "não"
 *    para altura > MAX_ALT, taxa > MAX_QPS e codecs pesados (VP9, AV1, HEVC) → o site manda H.264 até 480p30.
 * 2. Estado da página para o servidor (pelo fundo.js): vídeo tocando (e tamanho) e campo de texto em foco.
 */
'use strict';
const MAX_ALT = 480, MAX_QPS = 30, PESADO = /vp0?9|av01|vp8|hev1|hvc1|dvh1/i;

function leve(t) {
  t = String(t || '');
  if (PESADO.test(t)) return false;
  let m = /height=(\d+)/i.exec(t); if (m && +m[1] > MAX_ALT) return false;
  m = /framerate=(\d+)/i.exec(t); if (m && +m[1] > MAX_QPS) return false;
  return true;
}
try {
  const w = window.wrappedJSObject;
  for (const nome of ['MediaSource', 'ManagedMediaSource']) {
    const MS = w[nome];
    if (!MS || typeof MS.isTypeSupported !== 'function') continue;
    const orig = MS.isTypeSupported;
    exportFunction(function (t) { return leve(t) && orig.call(MS, t); }, MS, { defineAs: 'isTypeSupported' });
  }
  const mc = w.navigator.mediaCapabilities;
  if (mc && typeof mc.decodingInfo === 'function') {
    const origDI = mc.decodingInfo;
    exportFunction(function (cfg) {
      const v = cfg && cfg.video;
      if (v && ((v.height | 0) > MAX_ALT || (v.framerate | 0) > MAX_QPS || PESADO.test(String(v.contentType || ''))))
        return w.Promise.resolve(cloneInto({ supported: false, smooth: false, powerEfficient: false }, w));
      return origDI.call(mc, cfg);
    }, mc, { defineAs: 'decodingInfo' });
  }
} catch (e) { /* página especial (about:, PDF): segue sem o filtro */ }

/* ---- estado da página ---- */
let ultimo = '';
function campo(el) {
  if (!el) return null;
  if (el.isContentEditable) return 'texto';
  const tag = (el.tagName || '').toLowerCase();
  if (tag === 'textarea') return 'texto';
  if (tag !== 'input') return null;
  const tipo = (el.type || 'text').toLowerCase();
  if (tipo === 'password') return 'senha';
  return ['text', 'search', 'email', 'url', 'tel', 'number', ''].includes(tipo) ? 'texto' : null;
}
/* 0.6 (R1, 23/12): o campo em foco com posição NA TELA (pixels do Xvfb), texto que já existe e se é de várias linhas.
   O tablet põe o campo local por cima dele. Senha: nunca manda o valor. Posição: o quiosque não tem barra, a área da
   página começa em (0,0) da tela; mozInnerScreenX/Y dá o canto do quadro (iframe) em pixels CSS da tela. */
function info_campo(el) {
  const tipo = campo(el); if (!tipo) return null;
  const r = el.getBoundingClientRect(), z = window.devicePixelRatio || 1;
  let ox = 0, oy = 0;
  try { if (window !== window.top) { ox = window.mozInnerScreenX - window.screenX; oy = window.mozInnerScreenY - window.screenY; } } catch (e) { }
  const multi = el.isContentEditable || (el.tagName || '').toLowerCase() === 'textarea';
  let valor = '';
  if (tipo !== 'senha') valor = String(el.isContentEditable ? el.innerText : (el.value ?? '')).slice(0, 4000);
  return { tipo, multi, valor, dica: String(el.placeholder || el.getAttribute('aria-label') || '').slice(0, 80),
           x: Math.round(ox + r.left * z), y: Math.round(oy + r.top * z), w: Math.round(r.width * z), h: Math.round(r.height * z) };
}
function estado() {
  let video = null;
  for (const v of document.querySelectorAll('video')) {
    const r = v.getBoundingClientRect();
    if (!v.paused && !v.ended && v.readyState > 2 && r.width >= 160 && r.height >= 90) {
      if (!video || r.width * r.height > video.w * video.h)
        video = { x: Math.round(r.left), y: Math.round(r.top), w: Math.round(r.width), h: Math.round(r.height),
                  vw: v.videoWidth, vh: v.videoHeight, mudo: v.muted || v.volume === 0,
                  src: /^https?:/.test(v.currentSrc || '') ? v.currentSrc.slice(0, 600) : '' };
    }
  }
  const el = document.activeElement;
  const foco = campo(el);   /* sem gerenciador de janelas no Xvfb o hasFocus() pode ser falso */
  return { video, foco, campo: foco ? info_campo(el) : null, mudou };
}
function avisa(forca) {
  const e = estado(), s = JSON.stringify(e);
  if (forca || s !== ultimo) { ultimo = s; browser.runtime.sendMessage(e).catch(() => {}); }
}
let t_input = 0;
/* 0.7 (R4, modo página): contador de mudanças do documento (só o quadro principal), avisado depois de 600 ms quieto;
   o servidor só faz a página nova se a mudança veio logo depois de um toque/tecla do tablet ou do carregamento */
let mudou = 0, t_mut = 0;
if (window === window.top) {
  const obs = new MutationObserver(() => { clearTimeout(t_mut); t_mut = setTimeout(() => { mudou++; avisa(false); }, 600); });
  const liga = () => obs.observe(document.documentElement || document, { childList: true, subtree: true, characterData: true });
  if (document.documentElement) liga(); else document.addEventListener('DOMContentLoaded', liga);
}
for (const ev of ['playing', 'pause', 'ended', 'emptied', 'volumechange'])
  document.addEventListener(ev, () => avisa(false), true);
document.addEventListener('focusin', () => avisa(false), true);
document.addEventListener('focusout', () => setTimeout(() => avisa(false), 50), true);
document.addEventListener('input', () => { clearTimeout(t_input); t_input = setTimeout(() => avisa(false), 120); }, true);
window.addEventListener('scroll', () => { if (campo(document.activeElement)) { clearTimeout(t_input); t_input = setTimeout(() => avisa(false), 120); } }, { passive: true });
setInterval(() => avisa(true), 2000);   /* batimento: o servidor esquece quadros que sumiram */

/* texto vindo do tablet: entra no campo em foco como se fosse digitado (insertText dispara os eventos "input" que
   os sites esperam; React/Google incluídos). */
/* 0.7 (R4): mapa da página (links, campos e botões em pixels do DOCUMENTO na tela) e rolagem para o toque */
function mapa_pagina() {
  const z = window.devicePixelRatio || 1, sx = window.scrollX, sy = window.scrollY;
  for (const im of document.querySelectorAll('img[loading="lazy"]')) im.loading = 'eager';
  const de = document.documentElement, b = document.body || de;
  const W = Math.max(de.clientWidth, 1), H = Math.max(de.scrollHeight, b.scrollHeight, de.clientHeight);
  const itens = [];
  const sel = 'a[href], button, input, textarea, select, summary, label[for], [role="button"], [role="link"], [role="tab"], [role="menuitem"], [onclick], [contenteditable=""], [contenteditable="true"]';
  for (const el of document.querySelectorAll(sel)) {
    if (itens.length >= 1500) break;
    const r = el.getBoundingClientRect();
    if (r.width < 4 || r.height < 4) continue;
    const cs = getComputedStyle(el); if (cs.visibility === 'hidden' || cs.display === 'none') continue;
    const c = campo(el), tag = el.tagName.toLowerCase();
    const tipo = c === 'senha' ? 's' : c ? 'c' : (tag === 'a' && el.href) ? 'a' : 'b';
    let href = tipo === 'a' ? String(el.href).slice(0, 600) : '';
    if (/^javascript:/i.test(href)) href = '';
    itens.push([tipo, Math.round((r.left + sx) * z), Math.round((r.top + sy) * z), Math.round(r.width * z), Math.round(r.height * z), href,
                tipo === 'c' && (el.isContentEditable || tag === 'textarea') ? 1 : 0]);
  }
  return { w: Math.round(W * z), h: Math.round(H * z), dpr: z, vw: W, vh: window.innerHeight, sy: Math.round(sy * z),
           url: location.href, titulo: document.title, itens };
}
browser.runtime.onMessage.addListener(c => {
  if (c.tipo === 'pg_mapa') return window === window.top ? Promise.resolve(mapa_pagina()) : undefined;
  /* R2 (modo leitura, 0.8): o HTML da página como está (depois do JavaScript) para o Readability do servidor */
  if (c.tipo === 'pg_html') return window === window.top ? Promise.resolve({url: location.href, titulo: document.title,
      html: document.documentElement.outerHTML.slice(0, 3000000)}) : undefined;
  if (c.tipo === 'pg_rola') {   /* y em pixels da tela; devolve a rolagem real (pixels da tela) */
    if (window !== window.top) return undefined;
    const z = window.devicePixelRatio || 1;
    window.scrollTo({ left: 0, top: c.y / z, behavior: 'instant' });
    /* 0.8: onde está a área da página na tela (o clique do xdotool é em pixels da TELA) e a altura visível */
    return Promise.resolve({ sy: Math.round(window.scrollY * z), vh: Math.round(window.innerHeight * z),
                             ox: Math.round((window.mozInnerScreenX || 0) * z), oy: Math.round((window.mozInnerScreenY || 0) * z) });
  }
  const el = document.activeElement;
  if (!campo(el)) return;
  if (c.tipo === 'texto') {
    if (c.substitui) {   /* campo local do tablet: o texto novo substitui o que estava no campo */
      if (typeof el.select === 'function') el.select(); else document.execCommand('selectAll', false);
    }
    if (c.texto === '') { document.execCommand('delete', false); if ('value' in el && c.substitui && el.value) { el.value = ''; el.dispatchEvent(new Event('input', { bubbles: true })); } }
    else if (!document.execCommand('insertText', false, c.texto) && 'value' in el) {
      const i = el.selectionStart ?? el.value.length, f = el.selectionEnd ?? i;
      el.value = el.value.slice(0, i) + c.texto + el.value.slice(f);
      el.selectionStart = el.selectionEnd = i + c.texto.length;
      el.dispatchEvent(new Event('input', { bubbles: true }));
    }
    avisa(false);
  } else if (c.tipo === 'apaga') {
    document.execCommand('delete', false);
  }
});
