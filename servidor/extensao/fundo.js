/* fundo.js — junta o estado de todas as abas/quadros e manda ao tela-servidor.py (127.0.0.1:8096, só dentro do
 * contêiner; sem token porque a porta não sai do contêiner). Manda quando muda e a cada 2 s. */
'use strict';
const PORTA = 'http://127.0.0.1:8096/ext';
const quadros = new Map();   // "aba:quadro" -> {video, foco, t}
let ultimo = '';

browser.runtime.onMessage.addListener((m, s) => {
  if (!s.tab) return;
  quadros.set(s.tab.id + ':' + s.frameId, { aba: s.tab.id, video: m.video, foco: m.foco, campo: m.campo, mudou: m.mudou || 0, principal: s.frameId === 0, t: Date.now() });
  envia(false);
});
browser.tabs.onRemoved.addListener(id => { for (const k of [...quadros.keys()]) if (k.startsWith(id + ':')) quadros.delete(k); });

async function envia(forca) {
  let aba = null;
  try { [aba] = await browser.tabs.query({ active: true, currentWindow: true }); } catch (e) { }
  const agora = Date.now();
  let video = null, foco = null, campo = null, mudou = 0;
  for (const [k, q] of quadros) {
    if (agora - q.t > 5000) { quadros.delete(k); continue; }
    if (aba && q.aba !== aba.id) continue;
    if (q.video && (!video || q.video.w * q.video.h > video.w * video.h)) video = q.video;
    if (q.foco) { foco = q.foco; campo = q.campo || null; }
    if (q.principal) mudou = q.mudou;
  }
  const e = { video, foco, campo, mudou, url: aba ? aba.url : '', titulo: aba ? aba.title : '', carregando: aba ? aba.status === 'loading' : false };
  const s = JSON.stringify(e);
  if (!forca && s === ultimo) return;
  ultimo = s;
  try { await fetch(PORTA, { method: 'POST', body: s, headers: { 'Content-Type': 'application/json' } }); } catch (err) { }
}
browser.tabs.onUpdated.addListener(() => envia(false));
browser.tabs.onActivated.addListener(() => envia(false));
setInterval(() => envia(true), 2000);

/* comandos do tablet (texto para o campo em foco): espera no servidor (GET /cmd, até 20 s) e repassa à aba ativa;
   só o quadro (frame) com o campo em foco aplica. */
async function laco_cmd() {
  for (;;) {
    try {
      const r = await fetch('http://127.0.0.1:8096/cmd');
      const lote = await r.json();
      if (lote.length) {
        const [aba] = await browser.tabs.query({ active: true, currentWindow: true });
        if (aba) for (const c of lote) {
          if (c.tipo === 'nav') {   /* 0.7: voltar/avançar/recarregar pela API (o Alt+← do xdotool dependia do foco do X) */
            const f = { voltar: browser.tabs.goBack, avancar: browser.tabs.goForward, recarregar: browser.tabs.reload }[c.acao];
            if (f) await f(aba.id).catch(() => {});
          } else if (c.rid) responde(aba, c);   /* pedido com resposta (modo página): não espera, para não segurar a fila */
          else await browser.tabs.sendMessage(aba.id, c).catch(() => {});
        }
      }
    } catch (e) { await new Promise(ok => setTimeout(ok, 1000)); }
  }
}
laco_cmd();

/* 0.7 (R4, modo página): pedidos do servidor com resposta (rid). pg_mapa/pg_rola vão ao quadro principal da aba;
   pg_ladrilho captura um pedaço do DOCUMENTO (fora da área visível também) em PNG, já na escala da tela. */
async function responde(aba, c) {
  let r = null;
  try {
    if (c.tipo === 'pg_ladrilho') {
      const url = await browser.tabs.captureTab(aba.id, { format: 'png', rect: { x: 0, y: c.y, width: c.w, height: c.h }, scale: c.escala });
      r = { png: url.slice(url.indexOf(',') + 1) };
    } else r = await browser.tabs.sendMessage(aba.id, c, { frameId: 0 });
  } catch (e) { r = { erro: String(e).slice(0, 200) }; }
  try { await fetch('http://127.0.0.1:8096/r', { method: 'POST', body: JSON.stringify({ rid: c.rid, r }), headers: { 'Content-Type': 'application/json' } }); } catch (e) { }
}
