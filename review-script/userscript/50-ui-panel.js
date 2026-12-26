// sorcery-paratranz-review:module=50-ui-panel
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const ROOT_ID = 'sorcery-paratranz-review';
  const STYLE_ID = `${ROOT_ID}-style`;
  const UI_KEY = '__sorceryParaTranzReviewUI';
  const LIFECYCLE_KEY = '__sorceryParaTranzReviewLifecycle';
  const FILE_CACHE_SIZE = 6;
  const TAB_MARKER = 'data-sorcery-paratranz-review-tab';
  const TAB_LABEL = 'Sorcery校对';
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const fileIdOf = row => [row?.fileId, row?.file_id, row?.__fileId, row?.file?.id, row?.file]
    .find(value => (typeof value === 'number' || typeof value === 'string') && /^\d+$/.test(String(value)));
  const pathname = location => location?.pathname || String(location?.href || location || '').replace(/^[^:]+:\/\/[^/]+/, '').split(/[?#]/, 1)[0];
  const projectFromLocation = location => Number(/^\/projects\/(\d+)(?:\/|$)/.exec(pathname(location))?.[1]) || null;
  const isStringsRoute = location => /^\/projects\/\d+\/strings(?:\/|$)/.test(pathname(location));
  const reviewVersion = () => String(namespace.bundle?.VERSION || '开发版');

  const styles = `
    #${ROOT_ID}{
      --pt-panel:#ffffff;--pt-surface:#f7f9f8;--pt-card:#f3f6f5;--pt-card-elevated:#ffffff;
      --pt-ink:#1a2220;--pt-muted:#5b6965;--pt-line:#dce3e0;--pt-line-strong:#c4cfca;
      --pt-accent:#147a57;--pt-accent-hover:#0f6547;--pt-accent-ink:#ffffff;
      --pt-accent-soft:color-mix(in srgb,var(--pt-accent) 11%,transparent);
      --pt-accent-ring:color-mix(in srgb,var(--pt-accent) 22%,transparent);
      --pt-danger:#c0352b;--pt-danger-bg:color-mix(in srgb,#c0352b 8%,var(--pt-panel));
      --pt-shadow-sm:0 1px 2px rgba(15,28,23,.06);
      --pt-shadow-md:0 6px 18px rgba(15,28,23,.10);
      --pt-shadow-lg:0 20px 48px rgba(15,28,23,.18),0 2px 8px rgba(15,28,23,.08);
      --pt-scrim:rgba(15,23,20,.42);
      --pt-motion-fast:110ms;--pt-motion-ui:160ms;--pt-motion-panel:200ms;--pt-motion-exit:150ms;--pt-motion-theme:180ms;
      --pt-motion-ease:cubic-bezier(.22,1,.36,1);--pt-motion-press:cubic-bezier(.2,.8,.2,1);
      box-sizing:border-box;position:relative;display:flex;flex-direction:column;flex:1 1 auto;
      width:100%;min-width:0;min-height:0;height:100%;max-height:100%;overflow:hidden;
      color:var(--pt-ink);background:var(--pt-panel);color-scheme:light;
      font:14px/1.55 system-ui,-apple-system,"Segoe UI","PingFang SC","Noto Sans SC",sans-serif;
      -webkit-font-smoothing:antialiased;text-rendering:optimizeLegibility;
      transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),color var(--pt-motion-theme) var(--pt-motion-ease)
    }
    #${ROOT_ID}[data-viewport-limited="true"]{max-height:calc(100dvh - 3rem)}
    #${ROOT_ID}[data-sorcery-popout-shell="true"]{height:100dvh;max-height:100dvh}
    #${ROOT_ID}[data-theme="dark"]{
      --pt-panel:#191e24;--pt-surface:#14191f;--pt-card:#212830;--pt-card-elevated:#262e38;
      --pt-ink:#ebf0f3;--pt-muted:#96a4b0;--pt-line:#2f3944;--pt-line-strong:#42505f;
      --pt-accent:#52c997;--pt-accent-hover:#69d7a9;--pt-accent-ink:#0d1c15;
      --pt-accent-soft:color-mix(in srgb,var(--pt-accent) 14%,transparent);
      --pt-accent-ring:color-mix(in srgb,var(--pt-accent) 26%,transparent);
      --pt-danger:#ff8f87;--pt-danger-bg:color-mix(in srgb,#ff6b61 12%,var(--pt-panel));
      --pt-shadow-sm:0 1px 2px rgba(0,0,0,.28);
      --pt-shadow-md:0 8px 24px rgba(0,0,0,.38);
      --pt-shadow-lg:0 22px 54px rgba(0,0,0,.56),0 10px 20px rgba(0,0,0,.35);
      --pt-scrim:rgba(6,9,12,.64);color-scheme:dark
    }
    #${ROOT_ID} *,#${ROOT_ID} *::before,#${ROOT_ID} *::after{box-sizing:border-box}
    #${ROOT_ID} [hidden]{display:none!important}
    #${ROOT_ID} :where(button:not(.pt-flow-control)){font:inherit;color:inherit;max-width:100%;margin:0;cursor:pointer}
    #${ROOT_ID} button:not(.pt-flow-control):focus-visible,#${ROOT_ID} input:focus-visible,#${ROOT_ID} select:focus-visible{outline:2px solid var(--pt-accent);outline-offset:2px;box-shadow:0 0 0 3px var(--pt-accent-ring)}
    #${ROOT_ID} .pt-icon-button,#${ROOT_ID} .pt-button-primary,#${ROOT_ID} .pt-button-secondary,#${ROOT_ID} .pt-button-tertiary{
      scale:1;transition:background-color var(--pt-motion-fast) var(--pt-motion-press),border-color var(--pt-motion-fast) var(--pt-motion-press),
      color var(--pt-motion-fast) var(--pt-motion-press),box-shadow var(--pt-motion-fast) var(--pt-motion-press),
      opacity var(--pt-motion-fast) var(--pt-motion-press),scale var(--pt-motion-fast) var(--pt-motion-press)
    }
    #${ROOT_ID} .pt-icon-button{display:inline-grid;place-items:center;width:28px;height:28px;padding:0;border:0;border-radius:7px;background:transparent;color:var(--pt-muted);font-size:16px;line-height:1}
    #${ROOT_ID} .pt-icon-button:is(:hover,:focus-visible,[aria-expanded="true"]){background:var(--pt-card);color:var(--pt-ink)}
    #${ROOT_ID} .pt-icon-button:active:not(:disabled){scale:.97}
    #${ROOT_ID} .pt-refresh-button{width:26px;height:26px;border-radius:50%;font-size:15px}
    #${ROOT_ID} .pt-refresh-button:disabled{opacity:.55;cursor:wait}
    #${ROOT_ID} .pt-state-icon{display:inline-block;line-height:1;transform:rotate(0deg);transition:transform 220ms var(--pt-motion-ease)}
    #${ROOT_ID} [data-action="settings"]:hover:not([aria-expanded="true"]) .pt-state-icon{transform:rotate(22deg)}
    #${ROOT_ID} [data-action="settings"][aria-expanded="true"] .pt-state-icon{transform:rotate(60deg)}
    #${ROOT_ID} [data-action="manual-refresh"]:hover:not(:disabled):not([aria-busy="true"]) .pt-state-icon{transform:rotate(28deg)}
    #${ROOT_ID} [data-action="manual-refresh"][aria-busy="true"] .pt-state-icon{animation:pt-spin .85s cubic-bezier(.42,.08,.58,.92) infinite}
    #${ROOT_ID} .pt-popout-icon{display:inline-block;line-height:1;transition:transform var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} [data-action="open-popout"]:hover .pt-popout-icon{transform:translate(1px,-1px)}
    #${ROOT_ID} .pt-button-primary{display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:6px 13px;border:0;border-radius:7px;background:var(--pt-accent);color:var(--pt-accent-ink);font-size:12.5px;font-weight:600;line-height:1.35;box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-button-primary:hover:not(:disabled){background:var(--pt-accent-hover);box-shadow:0 2px 8px color-mix(in srgb,var(--pt-accent) 26%,transparent)}
    #${ROOT_ID} .pt-button-secondary{display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:6px 12px;border:1px solid var(--pt-line-strong);border-radius:7px;background:var(--pt-card-elevated);color:var(--pt-ink);font-size:12.5px;font-weight:500;line-height:1.35;box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-button-secondary:hover:not(:disabled){border-color:var(--pt-accent);color:var(--pt-accent);background:var(--pt-accent-soft)}
    #${ROOT_ID} .pt-button-tertiary{display:inline-flex;align-items:center;justify-content:center;gap:4px;padding:6px 10px;border:0;border-radius:7px;background:transparent;color:var(--pt-muted);font-size:12.5px;font-weight:500;line-height:1.35}
    #${ROOT_ID} .pt-button-tertiary:hover:not(:disabled){color:var(--pt-ink);background:color-mix(in srgb,var(--pt-ink) 6%,transparent)}
    #${ROOT_ID} .pt-button-primary:active:not(:disabled){scale:.97;box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-button-secondary:active:not(:disabled),#${ROOT_ID} .pt-button-tertiary:active:not(:disabled){scale:.97}
    #${ROOT_ID} .pt-button-primary:disabled,#${ROOT_ID} .pt-button-secondary:disabled,#${ROOT_ID} .pt-button-tertiary:disabled{opacity:.42;cursor:default;box-shadow:none}
    #${ROOT_ID} .pt-head{position:sticky;top:0;z-index:7;display:flex;align-items:center;justify-content:space-between;gap:8px;flex:0 0 auto;padding:7px 10px;border-bottom:1px solid var(--pt-line);background:var(--pt-panel);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-head-left,#${ROOT_ID} .pt-head-right{display:flex;align-items:center;gap:4px;min-width:0}
    #${ROOT_ID} .pt-title{font-size:13.5px;font-weight:650;letter-spacing:-.01em;line-height:1.35;color:var(--pt-ink);white-space:nowrap}
    #${ROOT_ID} .pt-flow-tools{position:relative;z-index:6;overflow:visible;display:flex;flex:0 0 auto;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:6px;padding:6px 10px;border-bottom:1px solid var(--pt-line);background:var(--pt-surface);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-flow-tools>div{display:contents}
    #${ROOT_ID} .pt-settings{flex:0 0 auto;min-height:0;max-height:min(54dvh,460px);overflow-y:auto;overflow-x:hidden;padding:10px;border-bottom:1px solid var(--pt-line);background:var(--pt-surface);overscroll-behavior:contain;scrollbar-gutter:stable;transition:opacity var(--pt-motion-panel) var(--pt-motion-ease),transform var(--pt-motion-panel) var(--pt-motion-ease),background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-settings-groups{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,220px),1fr));gap:8px}
    #${ROOT_ID} .pt-settings-group{display:flex;flex-direction:column;gap:10px;min-width:0;margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card-elevated);box-shadow:var(--pt-shadow-sm);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-settings-group-header{display:flex;align-items:center;justify-content:space-between;gap:8px;padding-bottom:6px;border-bottom:1px solid color-mix(in srgb,var(--pt-line) 70%,transparent)}
    #${ROOT_ID} .pt-settings-title{margin:0;font-size:12px;font-weight:700;letter-spacing:.02em;color:var(--pt-ink)}
    #${ROOT_ID} .pt-reset-group{display:inline-grid;place-items:center;width:22px;height:22px;padding:0;border-radius:6px;font-size:14px;line-height:1;transform:rotate(0deg);transition:transform var(--pt-motion-ui) var(--pt-motion-ease),color var(--pt-motion-fast) var(--pt-motion-press),background-color var(--pt-motion-fast) var(--pt-motion-press),opacity var(--pt-motion-fast) var(--pt-motion-press),scale var(--pt-motion-fast) var(--pt-motion-press)}
    #${ROOT_ID} .pt-reset-group:hover:not(:disabled){transform:rotate(-45deg)}
    #${ROOT_ID} .pt-reset-group:active:not(:disabled){scale:.97;transform:rotate(-65deg)}
    #${ROOT_ID} .pt-reset-group:disabled{opacity:.26}
    #${ROOT_ID} .pt-settings-controls{display:flex;align-items:center;flex-wrap:wrap;gap:8px 12px;min-width:0}
    #${ROOT_ID} .pt-settings-stack{flex-direction:column;align-items:stretch;gap:8px}
    #${ROOT_ID} .pt-switch{display:inline-flex;align-items:center;gap:8px;min-width:0;max-width:100%;margin:0;font-size:12.5px;color:var(--pt-ink);cursor:pointer;user-select:none}
    #${ROOT_ID} .pt-switch input{appearance:none;-webkit-appearance:none;position:relative;flex:0 0 34px;width:34px;height:20px;margin:0;padding:0;border:0;border-radius:999px;vertical-align:middle;background:color-mix(in srgb,var(--pt-muted) 28%,var(--pt-card));box-shadow:inset 0 1px 2px rgba(0,0,0,.09);cursor:pointer;transition:background-color var(--pt-motion-ui) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-press)}
    #${ROOT_ID} .pt-switch:hover input:not(:disabled){background:color-mix(in srgb,var(--pt-muted) 38%,var(--pt-card))}
    #${ROOT_ID} .pt-switch input::before{content:"";position:absolute;top:2px;left:2px;width:16px;height:16px;border-radius:999px;background:#ffffff;box-shadow:0 1px 3px rgba(0,0,0,.22),0 1px 1px rgba(0,0,0,.08);transform:translateX(0) scaleX(1);transition:transform 180ms var(--pt-motion-ease),background-color var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-switch input:checked{background:var(--pt-accent);box-shadow:inset 0 1px 1px rgba(0,0,0,.06)}
    #${ROOT_ID} .pt-switch:hover input:checked:not(:disabled){background:var(--pt-accent-hover)}
    #${ROOT_ID} .pt-switch input:checked::before{transform:translateX(14px) scaleX(1)}
    #${ROOT_ID} .pt-switch:active input:not(:disabled)::before{transform:translateX(1px) scaleX(1.125)}
    #${ROOT_ID} .pt-switch:active input:checked:not(:disabled)::before{transform:translateX(13px) scaleX(1.125)}
    #${ROOT_ID} .pt-select-field{display:inline-flex;align-items:center;gap:7px;min-width:0;max-width:100%;margin:0;font-size:12.5px;color:var(--pt-muted)}
    #${ROOT_ID} .pt-select-field select,#${ROOT_ID} .pt-token-field input{min-width:0;max-width:100%;margin:0;padding:5px 8px;border:1px solid var(--pt-line-strong);border-radius:7px;background:var(--pt-panel);color:var(--pt-ink);font:inherit;font-size:12.5px;line-height:1.35;transition:border-color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-select-field select:focus,#${ROOT_ID} .pt-token-field input:focus{outline:none;border-color:var(--pt-accent);box-shadow:0 0 0 3px var(--pt-accent-ring)}
    #${ROOT_ID} .pt-token-field{display:grid;grid-template-columns:minmax(0,1fr);gap:5px;width:100%;margin:0;font-size:12px;color:var(--pt-muted)}
    #${ROOT_ID} .pt-token-field input{width:100%;height:34px;padding:6px 10px}
    #${ROOT_ID} .pt-token-row,#${ROOT_ID} .pt-export-actions{display:flex;align-items:center;flex-wrap:wrap;gap:8px;width:100%}
    #${ROOT_ID} .pt-token-actions{display:flex;align-items:center;gap:6px;margin-left:auto}
    #${ROOT_ID} .pt-api-status,#${ROOT_ID} .pt-export-status{font-size:12px;line-height:1.45;color:var(--pt-muted);white-space:pre-wrap;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-api-status:empty,#${ROOT_ID} .pt-export-status:empty{display:none}
    #${ROOT_ID} .pt-settings-footer{display:flex;align-items:center;justify-content:flex-end;padding:8px 2px 0}
    #${ROOT_ID} .pt-review-version{font-size:11.5px;color:var(--pt-muted);font-variant-numeric:tabular-nums}
    #${ROOT_ID} [data-state="error"],#${ROOT_ID} [data-error="true"]{color:var(--pt-danger)}
    #${ROOT_ID} [data-state="done"]{color:var(--pt-accent)}
    #${ROOT_ID} .pt-body{display:flex;flex-direction:column;flex:1 1 auto;min-height:0;overflow-x:hidden;overflow-y:auto;overscroll-behavior:contain;background:var(--pt-panel)}
    #${ROOT_ID} .pt-fallback-status{flex:none;padding:8px 10px 0;font-size:12px;line-height:1.45;color:var(--pt-muted);white-space:pre-wrap}
    #${ROOT_ID} .pt-fallback-status:empty{display:none}
    #${ROOT_ID} .pt-card{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,19rem),1fr));align-items:start;gap:12px 18px;flex:0 0 auto;min-width:0;margin:8px 8px 0;padding:11px 13px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-card:not(:has([data-complete-language]:not([hidden]))){display:none}
    #${ROOT_ID} [data-complete-language]{display:grid;grid-template-columns:minmax(0,1fr);align-content:start;gap:5px;min-width:0}
    #${ROOT_ID} .pt-label{font-size:11.5px;line-height:1.35;font-weight:700;letter-spacing:.03em;color:var(--pt-muted)}
    #${ROOT_ID} [data-complete-language="chinese"]>.pt-label{color:var(--pt-accent)}
    #${ROOT_ID} .pt-source,#${ROOT_ID} .pt-translation{min-width:0;font-size:15px;line-height:1.6;white-space:pre-wrap;overflow-wrap:anywhere;color:var(--pt-ink)}
    #${ROOT_ID} .pt-translation[data-writeback-editor="true"],#${ROOT_ID} .pt-translation[contenteditable="true"]{outline:none;min-height:1.7em;padding:8px 10px;border:1px solid var(--pt-line-strong);border-radius:8px;background:var(--pt-card-elevated);cursor:text;box-shadow:inset 0 1px 2px rgba(0,0,0,.04);transition:border-color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-ease),background-color var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-translation[data-writeback-editor="true"]:focus,#${ROOT_ID} .pt-translation[contenteditable="true"]:focus{border-color:var(--pt-accent);box-shadow:0 0 0 3px var(--pt-accent-ring)}
    #${ROOT_ID} mark{background:color-mix(in srgb,var(--slot-color) 10%,transparent);color:inherit;border-bottom:2px solid color-mix(in srgb,var(--slot-color) 72%,transparent);border-radius:4px 4px 2px 2px;padding:0 2px;box-shadow:0 0 0 0 transparent;transition:background-color var(--pt-motion-ui) var(--pt-motion-ease),border-color var(--pt-motion-ui) var(--pt-motion-ease),box-shadow var(--pt-motion-ui) var(--pt-motion-ease)}
    #${ROOT_ID} mark[role="button"]{cursor:pointer}
    #${ROOT_ID} mark[role="button"]:hover{background:color-mix(in srgb,var(--slot-color) 19%,transparent);border-bottom-color:var(--slot-color)}
    #${ROOT_ID} mark[role="button"]:focus-visible{outline:2px solid var(--slot-color);outline-offset:1px}
    #${ROOT_ID} mark.is-current-entry{background:color-mix(in srgb,var(--slot-color) 24%,transparent);border-bottom-color:var(--slot-color);box-shadow:0 0 0 2px color-mix(in srgb,var(--slot-color) 22%,transparent),0 1px 3px color-mix(in srgb,var(--slot-color) 16%,transparent);border-radius:5px}
    #${ROOT_ID} .pt-flow{position:relative;flex:1 0 auto;min-height:200px;margin:8px;border:1px solid var(--pt-line);border-radius:10px;overflow:hidden;background:var(--pt-surface);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-head{padding:9px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-flow-tools{padding:7px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-settings{padding:12px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-card{margin:12px 16px 0;padding:14px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-flow{margin:12px 16px 16px}
    #${ROOT_ID} [data-field="battle"]{margin:10px 16px;line-height:1.65;white-space:pre-wrap;overflow-wrap:anywhere;font-size:13px;color:var(--pt-muted)}
    #${ROOT_ID} [data-field="battle"] p{margin:4px 0}
    #${ROOT_ID} [data-field="battle"] [data-round="current"]{color:var(--pt-ink)}
    #${ROOT_ID} .pt-writeback-actions{display:flex;align-items:center;flex-wrap:wrap;gap:8px;margin-top:8px;padding-top:8px;border-top:1px solid color-mix(in srgb,var(--pt-line) 75%,transparent);transition:opacity var(--pt-motion-ui) var(--pt-motion-ease),transform var(--pt-motion-ui) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-dialog{position:fixed;inset:0;z-index:2147483600;display:flex;align-items:center;justify-content:center;padding:20px;background:var(--pt-scrim);backdrop-filter:blur(4px);-webkit-backdrop-filter:blur(4px);opacity:1;transition:opacity var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-dialog-content{position:relative;display:flex;flex-direction:column;width:min(46rem,100%);max-height:calc(100dvh - 40px);min-height:0;overflow:hidden;border:1px solid var(--pt-line);border-radius:14px;background:var(--pt-panel);color:var(--pt-ink);box-shadow:var(--pt-shadow-lg);opacity:1;transform:translateY(0) scale(1);transition:transform var(--pt-motion-panel) var(--pt-motion-ease),opacity var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-dialog-header{display:flex;align-items:center;justify-content:space-between;gap:12px;flex:0 0 auto;padding:12px 16px;border-bottom:1px solid var(--pt-line);background:var(--pt-panel)}
    #${ROOT_ID} .pt-writeback-dialog-title{margin:0;font-size:14.5px;font-weight:650;line-height:1.35;color:var(--pt-ink)}
    #${ROOT_ID} .pt-writeback-close{font-size:20px;line-height:1}
    #${ROOT_ID} .pt-writeback-dialog-scroll{flex:1 1 auto;min-height:0;overflow-y:auto;overflow-x:hidden;padding:12px 16px;overscroll-behavior:contain;scrollbar-gutter:stable}
    #${ROOT_ID} .pt-writeback-dialog-footer{display:flex;align-items:center;justify-content:flex-end;gap:8px;flex:0 0 auto;padding:10px 16px;border-top:1px solid var(--pt-line);background:var(--pt-surface)}
    #${ROOT_ID} .pt-writeback-status{margin-bottom:8px;font-size:12.5px;line-height:1.45;color:var(--pt-muted);white-space:pre-wrap}
    #${ROOT_ID} .pt-writeback-status:empty,#${ROOT_ID} .pt-writeback-preview:empty{display:none}
    #${ROOT_ID} .pt-writeback-assignments{display:block;margin-bottom:12px;overflow:visible;pointer-events:auto}
    #${ROOT_ID} .pt-writeback-preview{display:flex;flex-direction:column;gap:8px}
    #${ROOT_ID} .pt-writeback-update-card{margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card);white-space:pre-wrap;overflow-wrap:anywhere;transition:border-color var(--pt-motion-fast) var(--pt-motion-ease),background-color var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-update-card:hover{border-color:var(--pt-line-strong)}
    #${ROOT_ID} .pt-writeback-entry-label{display:block;margin-bottom:6px;padding-bottom:6px;border-bottom:1px solid color-mix(in srgb,var(--pt-line) 70%,transparent);font-size:11.5px;line-height:1.4;color:var(--pt-muted)}
    #${ROOT_ID} .pt-writeback-diff{display:grid;grid-template-columns:minmax(0,1fr) auto minmax(0,1fr);align-items:start;gap:8px;font-size:13.5px;line-height:1.5}
    #${ROOT_ID} .pt-writeback-before{color:var(--pt-muted)}
    #${ROOT_ID} .pt-writeback-arrow{color:var(--pt-muted);opacity:.7;user-select:none}
    #${ROOT_ID} .pt-writeback-after{color:var(--pt-accent);font-weight:500}
    #${ROOT_ID} .pt-writeback-diff [data-empty="true"]{font-style:italic;opacity:.65}
    #${ROOT_ID} .pt-writeback-outcome{margin:0;padding:8px 12px;border:1px solid var(--pt-line);border-radius:8px;background:var(--pt-card);font-size:13px;line-height:1.45;transition:background-color var(--pt-motion-ui) var(--pt-motion-ease),border-color var(--pt-motion-ui) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-outcome[data-state="error"]{border-color:color-mix(in srgb,var(--pt-danger) 45%,transparent);background:var(--pt-danger-bg);color:var(--pt-danger)}
    #${ROOT_ID} .pt-assignment-ui{display:block;font-size:12.5px;color:var(--pt-muted);overflow:visible;pointer-events:auto}
    #${ROOT_ID} .pt-assignment-ui.pt-preselection-ui{position:relative;display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;align-items:stretch}
    #${ROOT_ID} .pt-preselection-ui[data-dragging="true"],#${ROOT_ID} .pt-preselection-ui[data-dragging="true"] *{cursor:grabbing!important;user-select:none}
    #${ROOT_ID} .pt-preselection-batch-heading,#${ROOT_ID} .pt-preselection-batch-progress,#${ROOT_ID} .pt-preselection-batch-nav,#${ROOT_ID} .pt-preselection-ui>.pt-preselection-error,#${ROOT_ID} .pt-preselection-ui>.pt-preselection-unmatched{grid-column:1/-1}
    #${ROOT_ID} .pt-preselection-batch-heading{display:flex;align-items:center;justify-content:space-between;gap:12px;min-width:0;padding:2px 0;color:var(--pt-ink);font-size:13px}
    #${ROOT_ID} .pt-preselection-batch-heading span{color:var(--pt-muted);font-size:12px;font-weight:500}
    #${ROOT_ID} .pt-preselection-batch-progress{height:4px;border-radius:999px;background:color-mix(in srgb,var(--pt-line-strong) 65%,transparent);overflow:hidden;font-size:0}
    #${ROOT_ID} .pt-preselection-batch-progress::before{content:"";display:block;width:100%;height:100%;background:var(--pt-accent);border-radius:inherit;transform-origin:left center;transform:scaleX(calc(var(--pt-batch-progress,0) / 100));transition:transform var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-preselection-card{position:relative;display:flex;align-items:flex-start;gap:8px;min-width:0;margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card-elevated);color:var(--pt-ink);box-shadow:var(--pt-shadow-sm);cursor:grab;touch-action:none;user-select:none;transition:transform var(--pt-motion-ui) var(--pt-motion-ease),border-color var(--pt-motion-fast) var(--pt-motion-ease),background-color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-ui) var(--pt-motion-ease),opacity var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-preselection-ui>.pt-preselection-card{min-height:96px;align-items:stretch}
    #${ROOT_ID} .pt-preselection-card:hover{border-color:var(--pt-line-strong);box-shadow:var(--pt-shadow-md);transform:translateY(-1px)}
    #${ROOT_ID} .pt-preselection-card:active:not([data-dragging="true"]){transform:scale(.99);box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-preselection-card[data-drop-target="true"]{border-color:var(--pt-accent);background:color-mix(in srgb,var(--pt-accent) 5%,var(--pt-card-elevated));box-shadow:0 0 0 2.5px var(--pt-accent-ring),var(--pt-shadow-md);transform:translateY(-1px)}
    #${ROOT_ID} .pt-preselection-card[data-dragging="true"]{opacity:.36;transform:scale(.985);box-shadow:none}
    #${ROOT_ID} .pt-preselection-handle{flex:0 0 auto;touch-action:none;cursor:grab;user-select:none;padding:2px 4px;border:0;border-radius:5px;background:transparent;color:var(--pt-muted);font-size:16px;line-height:1;transition:color var(--pt-motion-fast) var(--pt-motion-press),background-color var(--pt-motion-fast) var(--pt-motion-press)}
    #${ROOT_ID} .pt-preselection-handle:hover:not(:disabled){color:var(--pt-ink);background:var(--pt-card)}
    #${ROOT_ID} .pt-preselection-handle:active{cursor:grabbing}
    #${ROOT_ID} .pt-preselection-handle[aria-disabled="true"]{cursor:default;opacity:.32}
    #${ROOT_ID} .pt-preselection-pair{display:grid;grid-template-rows:1fr auto;align-content:stretch;gap:8px;min-width:0;width:100%;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-preselection-source,#${ROOT_ID} .pt-preselection-target{display:block;white-space:pre-wrap;line-height:1.5;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-preselection-source{padding-bottom:7px;border-bottom:1px solid color-mix(in srgb,var(--pt-line) 75%,transparent);color:var(--pt-muted);font-size:12px}
    #${ROOT_ID} .pt-preselection-target{color:var(--pt-ink);font-size:13.5px;font-weight:600}
    #${ROOT_ID} .pt-preselection-batch-nav{display:flex;align-items:center;justify-content:space-between;gap:8px;padding-top:4px}
    #${ROOT_ID} .pt-preselection-ui[data-card-mode="detailed"] .pt-preselection-card{min-height:144px}
    #${ROOT_ID} .pt-preselection-detail-leaves{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,150px),1fr));gap:6px;margin-top:6px}
    #${ROOT_ID} .pt-preselection-detail-pair{display:grid;gap:4px;min-width:0}
    #${ROOT_ID} .pt-preselection-detail-leaf{min-width:0;padding:5px 8px;border:1px solid var(--pt-line);border-radius:6px;background:var(--pt-card);text-align:left;overflow-wrap:anywhere;transition:border-color var(--pt-motion-fast) var(--pt-motion-press),background-color var(--pt-motion-fast) var(--pt-motion-press),scale var(--pt-motion-fast) var(--pt-motion-press)}
    #${ROOT_ID} .pt-preselection-detail-leaf[data-language="en"]{color:var(--pt-muted);font-size:11.5px}
    #${ROOT_ID} .pt-preselection-detail-leaf[data-language="zh"]{background:var(--pt-card-elevated);color:var(--pt-ink);font-weight:600}
    #${ROOT_ID} button.pt-preselection-detail-leaf:hover:not(:disabled){border-color:var(--pt-accent);background:var(--pt-accent-soft)}
    #${ROOT_ID} button.pt-preselection-detail-leaf:active:not(:disabled){scale:.97}
    #${ROOT_ID} .pt-preselection-nested-parent{display:flex;flex-direction:column;gap:10px}
    #${ROOT_ID} .pt-preselection-parent-card{padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-surface)}
    #${ROOT_ID} .pt-preselection-nested{margin-top:6px;padding:7px 9px;border:1px solid var(--pt-line);border-radius:7px;background:var(--pt-card)}
    #${ROOT_ID} .pt-preselection-error{display:block;padding:8px 10px;border:1px solid color-mix(in srgb,var(--pt-danger) 40%,transparent);border-radius:8px;background:var(--pt-danger-bg);color:var(--pt-danger)}
    #${ROOT_ID} .pt-preselection-unmatched{padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card)}
    #${ROOT_ID} .pt-preselection-placeholder{position:absolute;margin:0;border:1.5px dashed var(--pt-accent);border-radius:10px;background:var(--pt-accent-soft);pointer-events:none;transition:opacity var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-preselection-placeholder::before,#${ROOT_ID} .pt-preselection-placeholder::after{content:"";position:absolute;background:var(--pt-accent);opacity:0;transition:opacity var(--pt-motion-fast) var(--pt-motion-ease);pointer-events:none}
    #${ROOT_ID} .pt-preselection-placeholder::before{top:-8px;bottom:-8px;width:1px}
    #${ROOT_ID} .pt-preselection-placeholder::after{left:-8px;right:-8px;height:1px}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="start"]::before{left:0;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="center"]::before{left:50%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="end"]::before{left:100%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="start"]::after{top:0;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="center"]::after{top:50%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="end"]::after{top:100%;opacity:.35}
    #${ROOT_ID} .pt-preselection-ghost{position:fixed;z-index:2147483640;margin:0;opacity:.94;scale:1.015;pointer-events:none!important;box-shadow:var(--pt-shadow-lg);max-height:160px;overflow:hidden;will-change:transform;cursor:grabbing}
    #${ROOT_ID} .pt-preselection-ghost *{pointer-events:none!important}
    .sorcery-layout-resize-handle{position:absolute;top:0;bottom:0;right:var(--pt-sidebar-right-width,320px);width:6px;z-index:5;cursor:col-resize;touch-action:none;background:transparent}
    .sorcery-layout-resize-handle::after{content:"";position:absolute;top:0;bottom:0;left:50%;width:2px;transform:translateX(-50%);background:transparent;transition:background-color 120ms ease}
    .sorcery-layout-resize-handle:hover::after,.sorcery-layout-resize-handle:focus-visible::after{background:color-mix(in srgb,#147a57 65%,transparent)}
    @keyframes pt-spin{to{transform:rotate(360deg)}}
    @starting-style{
      #${ROOT_ID} .pt-settings{opacity:0;transform:translateY(-4px)}
      #${ROOT_ID} .pt-writeback-actions{opacity:0;transform:translateY(-3px)}
      #${ROOT_ID} .pt-writeback-dialog{opacity:0}
      #${ROOT_ID} .pt-writeback-dialog-content{opacity:0;transform:translateY(8px) scale(.985)}
    }
    @media(max-width:560px){
      #${ROOT_ID} .pt-writeback-dialog{padding:10px}
      #${ROOT_ID} .pt-writeback-dialog-content{max-height:calc(100dvh - 20px);border-radius:11px}
      #${ROOT_ID} .pt-writeback-dialog-scroll{padding:10px 12px}
      #${ROOT_ID} .pt-writeback-diff{grid-template-columns:minmax(0,1fr);gap:4px}
      #${ROOT_ID} .pt-writeback-arrow{display:none}
      #${ROOT_ID} .pt-assignment-ui.pt-preselection-ui{grid-template-columns:minmax(0,1fr);gap:8px}
      #${ROOT_ID} .pt-preselection-ui>.pt-preselection-card{min-height:0}
    }
    @media(prefers-reduced-motion:reduce){
      #${ROOT_ID},#${ROOT_ID} *,#${ROOT_ID} *::before,#${ROOT_ID} *::after,.sorcery-layout-resize-handle::after{transition:none!important;animation:none!important}
      #${ROOT_ID} button:active,#${ROOT_ID} .pt-preselection-card:hover,#${ROOT_ID} .pt-preselection-card:active{scale:1!important;transform:none!important}
    }
  `;

  function themeOf(document, setting, view) {
    if (setting !== 'auto') return setting;
    for (const node of [document.documentElement, document.body]) {
      const theme = node?.dataset?.theme || node?.dataset?.bsTheme;
      if (theme === 'light' || theme === 'dark') return theme;
      const classes = String(node?.className || '').split(/\s+/);
      if (classes.includes('theme-dark') || classes.includes('dark')) return 'dark';
      if (classes.includes('theme-light') || classes.includes('light')) return 'light';
    }
    const body = document.body;
    const color = view?.getComputedStyle?.(body)?.backgroundColor || body?.style?.backgroundColor || '';
    const rgb = color.match(/^rgba?\(\s*([\d.%]+)[,\s]+([\d.%]+)[,\s]+([\d.%]+)(?:[,\s/]+([\d.%]+))?\s*\)$/i);
    if (!rgb) return 'light';
    const [red, green, blue] = rgb.slice(1, 4).map(value => parseFloat(value) * (value.endsWith('%') ? 2.55 : 1));
    const alpha = rgb[4] ? parseFloat(rgb[4]) / (rgb[4].endsWith('%') ? 100 : 1) : 1;
    const brightness = (0.2126 * red + 0.7152 * green + 0.0722 * blue) * alpha + 255 * (1 - alpha);
    return brightness < 128 ? 'dark' : 'light';
  }

  const rowIdOf = row => {
    const raw = row?.id ?? row?.stringId ?? row?.string_id ?? row?.rowId ?? row?.csv_id;
    return raw != null && raw !== '' ? String(raw).trim() : '';
  };
  const rowKeyOf = row => {
    const raw = row?.key ?? row?.stringKey ?? row?.string_key ?? row?.relativeKey ?? row?.sentenceKey ?? row?.rootKey;
    return raw != null ? String(raw).trim() : '';
  };
  const rowIndexOf = row => {
    const raw = row?.rowIndex ?? row?.__rowIndex ?? row?.row_index ?? row?.occurrence ?? row?.occurrenceIndex
      ?? row?.occurrence_index ?? row?.rootRowIndex ?? row?.root_row_index ?? row?.index;
    return raw != null && raw !== '' && Number.isFinite(Number(raw)) ? Number(raw) : null;
  };
  const rowOrigOf = row => row?.original ?? row?.source ?? row?.english ?? row?.sourceText;
  const hasRowRoute = row => Boolean(row?.logicalRoute || row?.logical_route || row?.logicalFile || row?.logical_file
    || row?.sourceRoute || row?.source_route || row?.physicalRoute || row?.physical_route || row?.__file
    || row?.relative_path || row?.relativePath || row?.path || row?.file || row?.provenance);

  function findRow(index, query, core) {
    if (!index || !query) return null;
    if (index.rowPos?.has(query)) return query;
    const qKey = rowKeyOf(query);
    const qId = rowIdOf(query);
    const qFile = fileIdOf(query);
    const qOrig = rowOrigOf(query);
    const qOrigTrim = qOrig ? String(qOrig).trim() : '';
    const qIdx = rowIndexOf(query);
    const qHasRoute = hasRowRoute(query);
    let qRouteKey = null;
    const matchesCandidate = row => {
      const otherFile = fileIdOf(row);
      if (qFile != null && otherFile != null && String(qFile) !== String(otherFile)) return false;
      const dId = rowIdOf(row);
      if (qId && dId && dId !== qId) return false;
      if (qKey && rowKeyOf(row) !== qKey) return false;
      if (qOrigTrim) {
        const dOrig = rowOrigOf(row);
        if (qOrig !== dOrig && String(dOrig ?? '').trim() !== qOrigTrim) return false;
      }
      const dIdx = rowIndexOf(row);
      if (qIdx !== null && dIdx !== null && dIdx !== qIdx) return false;
      if (qHasRoute) {
        if (qRouteKey === null) {
          const wantedRoute = core.rowIdentity(query).route;
          qRouteKey = wantedRoute ? core.routeKey(wantedRoute) : '';
        }
        if (qRouteKey) {
          const actualRoute = core.rowIdentity(row).route;
          if (actualRoute && core.routeKey(actualRoute) !== qRouteKey) return false;
        }
      }
      return true;
    };
    // Try index.byKey BEFORE index.byId: byKey is built eagerly while byId is
    // a lazy 25k-row getter. Resolving via byKey first avoids an ~18ms full-file
    // scan on the first click while keeping exact id/occurrence semantics.
    if (qKey && index.byKey) {
      const byKey = index.byKey.get(qKey);
      if (byKey) {
        const list = Array.isArray(byKey) ? byKey : [byKey];
        if (qId) {
          let idHit = null;
          let idHits = 0;
          let hasIdless = false;
          for (let i = 0; i < list.length; i += 1) {
            const dId = rowIdOf(list[i]);
            if (dId === qId) {
              idHits += 1;
              if (matchesCandidate(list[i])) {
                if (idHit) return null;
                idHit = list[i];
              }
            } else if (!dId) {
              hasIdless = true;
            }
          }
          if (idHits > 0) return idHit;
          if (!hasIdless) return null;
        } else {
          let match = null;
          for (let i = 0; i < list.length; i += 1) {
            if (!matchesCandidate(list[i])) continue;
            if (match) return null;
            match = list[i];
          }
          return match;
        }
      }
    }
    const byId = qId ? index.byId?.get(qId) : null;
    const values = byId || (qKey ? index.byKey?.get(qKey) : index.keylessByOccurrence?.get(qIdx));
    if (!values) return null;
    const list = Array.isArray(values) ? values : [values];
    let match = null;
    for (let i = 0; i < list.length; i += 1) {
      if (!matchesCandidate(list[i])) continue;
      if (match) return null;
      match = list[i];
    }
    return match;
  }

  function flowSentenceOptions(sentence, complete = {}) {
    const template = sentence.kind === 'template';
    const sourceTemplate = sentence.sourceTemplate || sentence.row?.original || sentence.source;
    const targetTemplate = sentence.targetTemplate ?? sentence.templateTranslation ?? '';
    const source = template ? sourceTemplate : complete.english ?? sentence.englishComplete ?? sentence.source ?? '';
    const translation = template ? targetTemplate || source
      : complete.chinese ?? sentence.chineseComplete ?? sentence.translation ?? source;
    return { ...sentence, sentence, version: sentence.version, source, translation, context: sentence.context,
      slotBindings: sentence.slotBindings || [], sourceTemplate: template ? sourceTemplate : undefined,
      targetTemplate: template ? targetTemplate : undefined, currentRowOverlay: null };
  }

  function enabledRoute(location, options) {
    if (!isStringsRoute(location)) return false;
    const ids = options.projectIds ?? namespace.uiSettings.loadSettings().projectIds;
    return !ids.length || String(ids).split(/,\s*/).includes(String(projectFromLocation(location)));
  }

  function createUI(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc?.body || !doc.createElement) return null;
    const existing = win[UI_KEY];
    if (existing && !existing.destroyed) return existing;
    const deps = { ...namespace, ...options.deps };
    const { api, core, flow, layout, popout, routes, sentences, site } = deps;
    const settingsApi = namespace.uiSettings;
    const writebackApi = namespace.uiWriteback;
    const readOnly = Boolean(options.isPopoutChild);
    const settings = options.settings ? settingsApi.normalizeSettings(options.settings) : settingsApi.loadSettings();
    const host = options.host || doc.createElement('section');
    host.setAttribute('id', ROOT_ID);
    host.className = 'tab sorcery-review-tab';
    host.dataset.theme = themeOf(doc, settings.theme, win);
    if (readOnly && doc.documentElement?.dataset) doc.documentElement.dataset.theme = host.dataset.theme;
    if (!doc.getElementById?.(STYLE_ID)) {
      const style = doc.createElement('style');
      style.id = STYLE_ID;
      style.textContent = styles;
      (doc.head || doc.body).appendChild(style);
    }
    host.innerHTML = `<div class="pt-head">
      <div class="pt-head-left">
        <strong class="pt-title">Sorcery校对</strong>
        <button class="pt-icon-button pt-refresh-button" type="button" data-action="manual-refresh" title="刷新当前文件" aria-label="刷新当前文件" aria-busy="false"><span class="pt-state-icon" aria-hidden="true">↻</span></button>
      </div>
      <div class="pt-head-right">
        <button class="pt-icon-button pt-popout-button" type="button" data-action="open-popout" title="独立窗口" aria-label="独立窗口"><span class="pt-popout-icon" aria-hidden="true">↗</span></button>
        <button class="pt-icon-button pt-settings-button" type="button" data-action="settings" title="设置" aria-label="设置" aria-expanded="false"><span class="pt-state-icon" aria-hidden="true">⚙</span></button>
      </div></div>
      ${settingsApi.markup}
      <div class="pt-flow-tools" data-field="flow-tools"><div data-field="flow-language-controls"></div><div data-field="flow-navigation-controls"></div></div>
      <div class="pt-body"><div class="pt-fallback-status" data-field="fallback-status" role="status"></div>
      <div class="pt-card" role="group" aria-label="完整句对照">
        <section data-complete-language="english"><div class="pt-label">原文</div><div class="pt-source" data-field="sentence"></div></section>
        <section data-complete-language="chinese"><div class="pt-label">译文</div><div class="pt-translation" data-field="translation"
          role="textbox" aria-label="完整中文译文" aria-multiline="true" spellcheck="false"></div>${writebackApi.markup}</section>
      </div>
      <section data-field="battle" hidden></section>
      <div class="pt-flow" data-field="flow"></div></div>`;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const english = field('sentence');
    const chinese = field('translation');
    const graph = field('flow');
    const graphTools = field('flow-tools');
    const panelStatus = field('fallback-status');
    const body = host.querySelector('.pt-body');
    const state = { window: win, projectId: projectFromLocation(win.location), host, deps, settings, rows: [], fileCache: new Map(options.initialFileCache), activeRow: null, activeSentence: null,
      resolvedRow: null, loadedFile: null, loadingFile: null, requestSerial: 0, error: '', tokenStatus: '', destroyed: false };
    win[UI_KEY] = state;
    let entry = null;
    let request = null;
    let inventory = null;
    let stopCurrent = null;
    let observing = false;
    let lastRouteHref = win.location?.href;
    let lastRenderKey = null;
    let lastFlowSentence = null;
    let lastFlowMode = '';
    let complete = null;
    let targets = new WeakMap();
    let highlighted = [];
    let shownRow = null;
    let lastFollowKey = null;
    let markNodes = new Map();
    let liveEdit = null;
    let layoutSession = null;
    let popoutChild = null;
    let publishedSentence = null;
    const activeFile = () => {
      const row = state.activeRow;
      const rowFile = fileIdOf(row);
      const editorFile = row?.authoritative && !row.fileIdFromRoute ? rowFile : undefined;
      return String(editorFile ?? site?.currentFileId?.(win.location) ?? rowFile ?? state.loadedFile ?? '');
    };
    const setStatus = () => {
      settingsController.setApiStatus(state.error || state.tokenStatus, state.error);
      const warning = state.activeSentence?.untranslatedEnglishWarning?.message;
      const message = state.error || (state.loadingFile ? '正在读取当前文件…' : warning || '');
      if (panelStatus && panelStatus.textContent !== message) panelStatus.textContent = message;
    };

    function navigate(row) {
      if (!row || readOnly) return;
      const canonical = findRow(entry?.fastIndex, row, core);
      if (!canonical) return;
      const fileId = String(fileIdOf(canonical) ?? activeFile());
      if (core.rowIdentity(canonical).id) {
        onCurrent(canonical, { optimistic: true });
        site?.navigateTo?.({ candidates: [canonical] }, { fileId, document: doc });
      } else {
        const position = core.rowIdentity(canonical).index ?? entry.fastIndex.rowPos.get(canonical);
        if (fileId === activeFile() && site?.clickVisibleString?.(null, doc, canonical)) return;
        if (position != null) site?.setQuery?.(win.location, { file: fileId, page: Math.floor(position / 100) + 1 });
      }
    }

    function richText(element, value, styles = new Set()) {
      for (const part of value.split(/(<br\s*\/?\s*>|<\/?[ibt]>)/i)) {
        if (!part) continue;
        const tag = part.toLowerCase();
        if (/^<br\s*\/?\s*>$/.test(tag)) { element.appendChild(doc.createElement('br')); continue; }
        if (/^<\/?[ib]>$/.test(tag)) {
          if (tag[1] === '/') styles.delete(tag[2]);
          else styles.add(tag[1]);
          continue;
        }
        if (tag === '</t>') continue;
        let parent = element;
        for (const style of styles) parent = parent.appendChild(doc.createElement(style));
        parent.appendChild(doc.createTextNode(tag === '<t>' ? '\t' : part));
      }
    }

    function paint(element, value, language) {
      if (!element) return;
      const model = state.flowController?.model;
      const leaves = model?.languageLeaves?.[language] || [];
      const chunks = [];
      let leafIndex = 0;
      let rendered = '';
      function walk(node) {
        if (node.silent) return;
        if (node.type === 'sequence') { node.children.forEach(walk); return; }
        if (node.type === 'choice' || node.type === 'branch') {
          const fence = node.type === 'branch' ? '{{' : '{';
          chunks.push(fence);
          rendered += fence;
          node.options.forEach((branch, index) => {
            if (index) { chunks.push('|'); rendered += '|'; }
            walk(branch);
          });
          const closeFence = fence === '{{' ? '}}' : '}';
          chunks.push(closeFence);
          rendered += closeFence;
          return;
        }
        const leaf = leaves[leafIndex++];
        const text = node.type === 'token' ? `⟦${node.value}⟧` : String(node.value ?? '');
        rendered += text;
        chunks.push(leaf?.templateToken ? { text, leaf } : text);
      }
      element.replaceChildren();
      const ast = state.activeSentence?.sentenceAST?.[language] || model?.[language];
      if (ast) walk(ast);
      if (state.activeSentence?.sentenceAST && rendered.trim() !== value.trim()) value = rendered;
      if (!rendered || rendered.trim() !== value.trim()) return richText(element, value);
      const styles = new Set();
      const keepBoundary = rendered === value;
      const start = keepBoundary ? 0 : rendered.length - rendered.trimStart().length;
      const end = keepBoundary ? rendered.length : rendered.trimEnd().length;
      let offset = 0;
      if (!keepBoundary) richText(element, value.match(/^\s*/)[0], styles);
      for (const chunk of chunks) {
        const raw = typeof chunk === 'string' ? chunk : chunk.text;
        const text = raw.slice(Math.max(start - offset, 0), Math.max(end - offset, 0));
        offset += raw.length;
        if (!text) continue;
        if (typeof chunk === 'string') { richText(element, text, styles); continue; }
        const { leaf } = chunk;
        const mark = doc.createElement('mark');
        richText(mark, text, styles);
        mark.dataset.slot = leaf.templateToken;
        mark.style.setProperty('--slot-color', leaf.templateColor || '#4b91d1');
        markNodes.set(`${language}:${leaf.path}`, mark);
        if (!readOnly && leaf.templateRows?.length === 1) {
          mark.tabIndex = 0;
          mark.setAttribute('role', 'button');
          mark.addEventListener('click', () => navigate(leaf.templateRows[0]));
          mark.addEventListener('keydown', event => {
            if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); navigate(leaf.templateRows[0]); }
          });
        }
        element.appendChild(mark);
      }
      if (!keepBoundary) richText(element, value.slice(value.trimEnd().length), styles);
    }

    function highlight({ follow = false } = {}) {
      const { resolvedRow: row, activeSentence: sentence, flowController } = state;
      if (row && sentence && flowController?.model && !targets.has(row)) {
        targets.set(row, sentences.flowTargetForRow?.(sentence, row, flowController.model, sentence.rows, settings.flowLanguage));
      }
      const target = row && targets.get(row);
      const paths = target?.paths || [];
      flowController?.highlightCurrent?.(paths);
      for (let i = 0; i < highlighted.length; i += 1) highlighted[i].classList.toggle('is-current-entry', false);
      highlighted = [];
      for (let i = 0; i < paths.length; i += 1) {
        const mark = markNodes.get(paths[i]);
        if (mark) {
          mark.classList.toggle('is-current-entry', true);
          highlighted.push(mark);
        }
      }
      if (follow && settings.autoFollowCurrent && paths.length) {
        flowController?.followCurrent?.(paths, { autoFollowCurrent: true });
      }
    }

    function syncAutoFollow() {
      const fc = state.flowController;
      if (!fc) return;
      if (typeof fc.setAutoFollow === 'function') fc.setAutoFollow(settings.autoFollowCurrent);
      else fc.updatePreferences?.({ autoFollowCurrent: settings.autoFollowCurrent });
      if (!settings.autoFollowCurrent) fc.cancelCamera?.();
    }

    function render() {
      if (state.destroyed) return;
      setStatus();
      const sentence = state.activeSentence;
      const viewChanged = lastRenderKey !== sentence || !complete;
      const rowChanged = shownRow !== state.resolvedRow;
      let followChanged = false;
      if (rowChanged) {
        const nextFollowKey = state.resolvedRow ? core.rowIdentityKey(state.resolvedRow) : null;
        followChanged = nextFollowKey !== lastFollowKey;
        lastFollowKey = nextFollowKey;
      }
      if (graph && graph.hidden === settings.flowEnabled) graph.hidden = !settings.flowEnabled;
      if (graphTools && graphTools.hidden === settings.flowEnabled) graphTools.hidden = !settings.flowEnabled;
      const theme = host.dataset.theme;
      const mode = `${settings.flowLanguage}\0${theme}`;
      const flowNeedsBuild = Boolean(graph && sentence && settings.flowEnabled
        && (lastFlowSentence !== sentence || lastFlowMode !== mode));
      const flowNeedsDestroy = Boolean((!sentence || !settings.flowEnabled) && state.flowController);
      // Ultra-fast O(1) path for same-sentence row switches: skip sentence HTML
      // re-render and flowchart rebuild completely, only toggling cached marks
      // and updating lightweight flow highlight / camera follow.
      if (!viewChanged && !flowNeedsBuild && !flowNeedsDestroy) {
        if (rowChanged) highlight({ follow: followChanged });
        shownRow = state.resolvedRow;
        publishPopout();
        return;
      }
      if (viewChanged) {
        targets = new WeakMap();
        lastRenderKey = sentence;
        complete = sentence ? sentences.completeSentenceView(sentence) : { english: '等待当前词条', chinese: '' };
        writeback.show(sentence, complete.chinese);
        if (!readOnly) state.battle = sentence && sentences.battleContext?.(entry?.fastIndex, state.resolvedRow);
        const battle = field('battle');
        if (battle) {
          battle.hidden = !state.battle;
          battle.replaceChildren();
          const labels = state.battle?.play
            ? [['previous', '前一条'], ['current', '当前台词'], ['next', '后一条'], ['format', '本回合']]
            : [['previous', '上回合'], ['current', '本回合'], ['next', '下回合']];
          for (const [key, label] of labels) {
            const round = state.battle?.[key];
            if (!round) continue;
            const line = doc.createElement('p');
            line.dataset.round = key;
            richText(line, label + '　' + (round.chinese || round.english));
            battle.appendChild(line);
          }
          if (state.battle?.example) {
            const line = doc.createElement('p');
            richText(line, '衔接示例　' + state.battle.example);
            battle.appendChild(line);
          }
        }
      }
      let flowChanged = false;
      let newlyCreatedFlow = false;
      if (flowNeedsBuild) {
        const hadFlow = Boolean(state.flowController);
        const input = flowSentenceOptions(sentence, complete);
        const graphOptions = { mode: settings.flowLanguage, theme, autoFollowCurrent: settings.autoFollowCurrent,
          externalVerticalScroll: true, externalScrollElement: body,
          languageControlsHost: field('flow-language-controls'), navigationControlsHost: field('flow-navigation-controls'),
          onModeChange(language) {
            if (settings.flowLanguage === language) return;
            if (readOnly) settings.flowLanguage = language;
            else Object.assign(settings, settingsApi.saveSettings({ ...settings, flowLanguage: language }));
            lastFlowMode = `${language}\0${host.dataset.theme}`;
            targets = new WeakMap();
            highlight();
          },
          onSelect(_path, hit) {
            const row = sentences.rowsForFlowEntry?.(state.activeSentence, hit, state.activeSentence.rows)?.[0];
            navigate(row);
          },
        };
        try {
          if (state.flowController?.render) state.flowController.render({ ...input, ...graphOptions });
          else state.flowController = flow?.render?.(graph, input, graphOptions);
        } catch (_) {
          state.flowController?.destroy?.();
          state.flowController = null;
          graph.textContent = '流程图不可用';
        }
        lastFlowSentence = sentence;
        lastFlowMode = mode;
        targets = new WeakMap();
        flowChanged = true;
        newlyCreatedFlow = !hadFlow && Boolean(state.flowController);
      } else if (flowNeedsDestroy) {
        state.flowController.destroy?.();
        state.flowController = null;
        lastFlowSentence = null;
        targets = new WeakMap();
      }
      if (viewChanged || (flowChanged && !markNodes.size)) {
        markNodes = new Map();
        highlighted = [];
        paint(english, complete.english, 'english');
        if (!writeback.editable) paint(chinese, complete.chinese, 'chinese');
      }
      if (viewChanged || rowChanged || flowChanged) highlight({ follow: followChanged || newlyCreatedFlow });
      shownRow = state.resolvedRow;
      publishPopout();
    }

    function fallback(row) {
      return { kind: 'fallback', source: core.rowIdentity(row).original, translation: translationOf(row), row, rows: [row] };
    }

    function select(preResolved) {
      const row = state.resolvedRow = preResolved !== undefined ? preResolved : findRow(entry?.fastIndex, state.activeRow, core);
      state.activeSentence = (row && sentences.rebuildCurrent(entry.rows, row, { fastIndex: entry.fastIndex }))
        || (state.activeRow ? fallback(state.activeRow) : null);
      render();
      writeback.applyDraft();
    }

    function patch(target, translation, fileEntry = entry, saved = false) {
      if (!fileEntry) return false;
      const row = findRow(fileEntry.fastIndex, target, core);
      if (!row) return false;
      if (saved) fileEntry.baselines.delete(row);
      else if (!fileEntry.baselines.has(row)) fileEntry.baselines.set(row, translationOf(row));
      return sentences.patchRowTranslation(fileEntry.fastIndex, row, translation);
    }

    function cancelRequest() {
      state.requestSerial++;
      request?.controller.abort();
      request = null;
      state.loadingFile = null;
      const button = action('manual-refresh');
      if (button) { button.disabled = false; button.setAttribute('aria-busy', 'false'); }
    }

    function useEntry(fileId, nextEntry) {
      state.fileCache.delete(nextEntry);
      state.fileCache.set(nextEntry, nextEntry);
      while (state.fileCache.size > FILE_CACHE_SIZE) state.fileCache.delete(state.fileCache.keys().next().value);
      entry = nextEntry;
      state.rows = entry.rows;
      state.loadedFile = fileId;
      state.loadingFile = null;
      state.error = '';
      if (liveEdit?.fileId === fileId) patch(liveEdit.row, liveEdit.translation);
      select();
    }

    async function loadFile(value, options = {}) {
      const fileId = String(value ?? '');
      if (!fileId || !api?.fileStrings || readOnly || state.destroyed) return { ok: false };
      if (!options.force && request?.fileId === fileId) return request.promise;
      cancelRequest();
      const cached = [...state.fileCache.values()].find(item => item.ids.has(fileId));
      if (!options.force && cached) { useEntry(fileId, cached); return { ok: true, rows: cached.rows }; }
      if (state.loadedFile !== fileId) { entry = null; state.rows = []; state.loadedFile = null; }
      const work = request = { fileId, controller: new AbortController() };
      const { signal } = work.controller;
      state.loadingFile = fileId;
      state.error = '';
      state.tokenStatus = '';
      const promise = work.promise = (async () => {
        try {
          if (!inventory || options.force) {
            const pending = inventory = Promise.resolve().then(() => api.files?.()).catch(() => []);
            void pending.then(files => { if (inventory === pending && !files?.length) inventory = null; });
          }
          const fetchOptions = { signal, force: Boolean(options.force) };
          const first = api.fileStrings(fileId, fetchOptions);
          let group = [];
          const groupRows = inventory.then(files => {
            if (request !== work || state.destroyed || !routes?.loadFileGroup) return first;
            group = routes.siblingFiles(files, fileId);
            return routes.loadFileGroup(api, fileId, first, files, { ...fetchOptions, siblings: group,
              refreshTopology: options.reason === 'manual-refresh' });
          });
          const [, rows] = await Promise.all([first, groupRows]);
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          if (!Array.isArray(rows)) throw new Error('无法读取当前文件');
          if (!routes?.loadFileGroup) await namespace.topology?.ensureForRows(rows, '', { signal,
            refresh: options.reason === 'manual-refresh' });
          if (request !== work || state.destroyed || signal.aborted) return { ok: false, cancelled: true };
          const ids = new Set([fileId, ...group.map(file => String(file.id ?? file.file_id ?? file.fileId))]);
          if (cached) state.fileCache.delete(cached);
          if (options.reason === 'manual-refresh' && rows.some(row => row?.key?.[0] === '/'
            && namespace.topology?.volumeOf?.(row.key))) state.fileCache.clear();
          useEntry(fileId, { ids, rows, fastIndex: sentences.buildFastIndex(rows), baselines: new WeakMap() });
          return { ok: true, rows };
        } catch (error) {
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          state.loadingFile = null;
          state.error = error?.message || '无法读取当前文件';
          select();
          return { ok: false, error };
        } finally {
          if (request === work) request = null;
        }
      })();
      select();
      return promise;
    }

    function onCurrent(row, event = {}) {
      if (state.destroyed || readOnly || event.state === 'ambiguous') return;
      if (event.state === 'loading-file') { followFile(); return; }
      const previous = state.activeRow;
      state.activeRow = row;
      if (!core.sameRow(previous, row)) { liveEdit = null; writeback.selectionChanged(); }
      if (!row) { select(null); return; }
      const file = activeFile();
      const live = typeof row.translation === 'string' || typeof row.translated === 'string';
      if (event.reason === 'editor-change' && live) liveEdit = { fileId: file, row, translation: translationOf(row) };
      if (file && (file !== state.loadedFile || (request && request.fileId !== file))) { void loadFile(file); return; }
      const resolved = findRow(entry?.fastIndex, row, core);
      if (liveEdit?.row === row && resolved) patch(resolved, liveEdit.translation);
      else if (resolved && resolved === state.resolvedRow && state.activeSentence && state.activeSentence.kind !== 'fallback'
        && event.reason !== 'editor-change') {
        writeback.applyDraft();
        return;
      }
      select(resolved);
    }

    function onSetting(key) {
      if (key === 'topologyBaseUrl') {
        const file = activeFile();
        state.fileCache.clear();
        entry = null;
        state.rows = [];
        state.loadedFile = null;
        if (file) void loadFile(file, { force: true });
        else select();
        return;
      }
      if (key === 'autoFollowCurrent') {
        syncAutoFollow();
        if (!settings.autoFollowCurrent) state.flowController?.cancelCamera?.();
        else highlight({ follow: true });
        publishPopout();
        return;
      }
      if (!key || key === 'showEnglishSentence' || key === 'showChineseSentence') {
        for (const language of ['english', 'chinese']) {
          const element = host.querySelector(`[data-complete-language="${language}"]`);
          if (element) element.hidden = !settings[language === 'english' ? 'showEnglishSentence' : 'showChineseSentence'];
        }
      }
      if (!key || key === 'theme') {
        host.dataset.theme = themeOf(doc, settings.theme, win);
        if (readOnly && doc.documentElement?.dataset) doc.documentElement.dataset.theme = host.dataset.theme;
      }
      if (!key) syncAutoFollow();
      if (key === 'reverseMappingEnabled' || key === 'writebackSubmitMode') {
        writeback.hide();
        complete = null;
      }
      render();
    }

    const settingsController = settingsApi.mount({ host, window: win, document: doc, deps, settings, readOnly, onChange: onSetting,
      onTokenChange() {
        const file = activeFile();
        cancelRequest();
        inventory = null;
        entry = null;
        state.fileCache.clear();
        liveEdit = null;
        state.rows = [];
        state.loadedFile = null;
        if (file) void loadFile(file, { force: true });
        else select();
      },
    });
    const writeback = writebackApi.mount({ host, window: win, document: doc, deps, settings, readOnly,
      currentRow: () => entry?.ids.has(activeFile()) ? findRow(entry.fastIndex, state.activeRow, core) : null,
      resolveUpdateRow: row => findRow(entry?.fastIndex, row, core),
      baselineForRow: row => entry?.baselines.get(row) ?? translationOf(row),
      onSaved(update, result) {
        if (liveEdit && core.sameRow(liveEdit.row, update.row)) liveEdit = null;
        for (const cached of state.fileCache.values()) patch(update.row, result.translation, cached, true);
      },
      afterSave: select,
    });

    function stopLayout() {
      layoutSession?.controller?.destroy?.();
      layoutSession?.handle.remove?.();
      layoutSession = null;
    }

    function syncLayout() {
      if (readOnly || !layout?.createLayoutController || !layout.isSupportedLayout) return;
      const sidebar = findRightSidebar(doc, site);
      const native = site?.currentEditorState?.(doc);
      const parentOf = node => node?.parentElement || node?.parentNode;
      const parent = parentOf(sidebar);
      let editor = native?.root;
      while (editor && editor !== parent && parentOf(editor) !== parent) editor = parentOf(editor);
      const compact = win.innerWidth > 0 && win.innerWidth < 1200;
      const sameColumns = layoutSession && layoutSession.sidebar === sidebar && layoutSession.editor === editor && layoutSession.parent === parent;
      const supported = () => !compact && layout.isSupportedLayout({ document: doc, editor, sidebar, container: parent });
      if (sameColumns && parentOf(layoutSession.handle) === parent && supported()) return;
      stopLayout();
      if (!supported()) return;
      const handle = doc.createElement('div');
      handle.className = 'sorcery-layout-resize-handle';
      handle.setAttribute('data-sorcery-layout-resize', 'true');
      handle.setAttribute('role', 'separator');
      handle.setAttribute('aria-label', '调整编辑器与校对栏宽度');
      handle.tabIndex = 0;
      parent.insertBefore(handle, sidebar);
      const controller = layout.createLayoutController({ document: doc, editor, sidebar, container: parent, handle, storage: settingsApi.storage,
        onInvalid: stopLayout,
      });
      if (controller) layoutSession = { sidebar, editor, parent, handle, controller };
      else handle.remove();
    }

    function followFile() {
      const file = activeFile();
      if (file && (file !== state.loadedFile || (request && request.fileId !== file))) void loadFile(file);
    }

    function syncRoute(refresh = false) {
      if (!observing || state.destroyed) return;
      const href = win.location?.href;
      if (href !== lastRouteHref) {
        lastRouteHref = href;
        stopCurrent?.notifyRouteChange?.();
      } else if (refresh) stopCurrent?.refresh?.();
      else return;
      followFile();
    }

    function begin() {
      if (readOnly || state.destroyed) return;
      if (!observing) {
        observing = true;
        stopCurrent = site?.subscribeCurrent?.(onCurrent, { document: doc })
          || site?.onSentenceChange?.(onCurrent, { document: doc, raw: true });
      }
      syncRoute(true);
      syncLayout();
    }

    const popoutSettings = () => ({ ...settings, theme: host.dataset.theme });

    function publishPopout() {
      if (!popoutChild || popoutChild.destroyed) return;
      const row = state.resolvedRow || state.activeRow;
      const key = row ? core.rowIdentityKey(row) : null;
      const childSettings = popoutSettings();
      if (publishedSentence !== state.activeSentence) {
        publishedSentence = state.activeSentence;
        popoutChild.stateFromParent(publishedSentence, key, childSettings, state.battle);
      } else popoutChild.highlightFromParent(key, childSettings);
    }

    const popoutManager = readOnly ? null : popout?.createPopout?.({ window: win, document: doc, role: 'parent',
      onShellReady(childDocument, childHost, childWindow) {
        if (!childDocument?.body || !childHost || !childWindow) return;
        if (popoutChild?.window === childWindow && !popoutChild.destroyed) return;
        popoutChild?.destroy();
        popoutChild = createUI({ document: childDocument, host: childHost, window: childWindow, deps: { ...deps, api: null },
          settings: popoutSettings(), standalone: true, isPopoutChild: true });
        publishedSentence = undefined;
        publishPopout();
      },
    });
    state.popoutManager = popoutManager;
    state.stateFromParent = (snapshot, key, viewSettings, battle) => {
      if (!readOnly) return;
      state.battle = battle;
      state.activeSentence = snapshot;
      state.rows = state.activeSentence?.rows || [];
      state.popoutRows = new Map(state.rows.map(row => [core.rowIdentityKey(row), row]));
      state.highlightFromParent(key, viewSettings);
    };
    state.highlightFromParent = (key, viewSettings) => {
      if (!readOnly || state.destroyed) return;
      state.resolvedRow = state.popoutRows?.get(key) || state.activeSentence?.row;
      if (Object.keys(settings).some(name => settings[name] !== viewSettings[name])) {
        Object.assign(settings, viewSettings);
        onSetting();
      } else render();
    };
    action('open-popout')?.addEventListener('click', () => {
      if (!popoutManager?.open()) {
        state.error = '浏览器未能打开独立窗口。';
        setStatus();
      }
    });
    const refresh = action('manual-refresh');
    if (readOnly) {
      if (refresh) refresh.hidden = true;
      const button = action('open-popout');
      if (button) button.hidden = true;
    }
    refresh?.addEventListener('click', async () => {
      const file = activeFile();
      if (!file || refresh.disabled || readOnly) return;
      const pending = state.loadFile(file, { force: true, reason: 'manual-refresh' });
      const serial = state.requestSerial;
      refresh.disabled = true;
      refresh.setAttribute('aria-busy', 'true');
      state.tokenStatus = '正在刷新当前文件译文…';
      setStatus();
      try {
        const result = await pending;
        if (state.destroyed || serial !== state.requestSerial || activeFile() !== file) return;
        state.tokenStatus = result?.ok ? '已刷新当前文件译文。' : '';
        if (!result?.ok && !result?.cancelled) state.error ||= result?.error?.message || '刷新失败';
      } finally {
        if (!state.destroyed && serial === state.requestSerial) {
          refresh.disabled = false;
          refresh.setAttribute('aria-busy', 'false');
          setStatus();
        }
      }
    });

    state.render = render;
    state.onCurrent = onCurrent;
    state.loadFile = loadFile;
    state.syncRoute = syncRoute;
    state.syncLayout = syncLayout;
    state.syncTheme = () => onSetting('theme');
    state.wasVisible = Boolean(options.initialVisible);
    state.onPanelShown = () => { state.wasVisible = true; begin(); };
    state.onPanelHidden = () => { state.wasVisible = false; };
    const onExit = event => { if (!event?.persisted) state.destroy(); };
    state.destroy = () => {
      if (state.destroyed) return;
      state.destroyed = true;
      cancelRequest();
      if (typeof stopCurrent === 'function') stopCurrent();
      else stopCurrent?.disconnect?.();
      state.flowController?.destroy?.();
      settingsController.destroy();
      writeback.destroy();
      popoutChild?.destroy();
      popoutManager?.close?.();
      stopLayout();
      win.removeEventListener?.('pagehide', onExit);
      win.removeEventListener?.('resize', syncLayout);
      state.mountController?.destroy?.();
      host.remove?.();
      state.fileCache.clear();
      if (win[UI_KEY] === state) win[UI_KEY] = null;
    };
    win.addEventListener?.('pagehide', onExit);
    win.addEventListener?.('resize', syncLayout);
    state.mount = () => {
      if (state.destroyed || state.mountController) return state.mountController;
      if (!options.standalone && site?.mountPanel) {
        state.mountController = site.mountPanel({ document: doc, element: host, reference: options.reference,
          initialVisible: state.wasVisible, onShow: state.onPanelShown, onHide: state.onPanelHidden });
        if (!state.mountController && !options.host) { state.destroy(); return null; }
      }
      if (!state.mountController) {
        if (!options.host) doc.body.appendChild(host);
        host.dataset.viewportLimited = String(!site?.hasPanelHeight?.(host.parentElement || host.parentNode, doc));
        begin();
      }
      return state.mountController;
    };
    if (!options.deferMount) state.mount();
    onSetting();
    return state.destroyed ? null : state;
  }

  function findRightSidebar(doc, site) {
    const sidebar = site?.findRightSidebar?.(doc, true) || doc?.querySelector?.('.sidebar-right');
    return sidebar && sidebar.isConnected !== false && site?.visibleNode?.(sidebar) !== false ? sidebar : null;
  }

  function isMountHealthy(state, sidebar) {
    const controller = state?.mountController;
    const tab = controller?.tab;
    return Boolean(state && !state.destroyed && sidebar && tab && tab.isConnected !== false && sidebar.contains(tab)
      && state.deps.site?.visibleNode?.(tab) !== false && tab.getAttribute(TAB_MARKER) === 'tab' && tab.textContent.trim() === TAB_LABEL
      && state.host.isConnected !== false && sidebar.contains(state.host) && state.deps.site?.hasNativeTab?.(tab)
      && (!controller.isVisible() || (controller.isCurrentActive() && state.deps.site.visibleNode(state.host))));
  }

  function mountIfNeeded(state, doc, sidebar) {
    if (isMountHealthy(state, sidebar)) {
      state.syncRoute();
      state.syncLayout();
      return;
    }
    const { host, mountController, deps: { site } } = state;
    const reference = sidebar && site?.findTabReference?.(doc, sidebar);
    if (!reference && mountController && sidebar?.contains(mountController.tab) && site.visibleNode(mountController.tab)) return;
    const wasVisible = Boolean(state.wasVisible || mountController?.isVisible?.());
    mountController?.destroy?.();
    state.mountController = null;
    state.wasVisible = wasVisible;
    host.remove?.();
    if (reference) {
      state.mountController = site.mountPanel({ document: doc, sidebar, element: host, reference,
        initialVisible: wasVisible, onShow: state.onPanelShown, onHide: state.onPanelHidden });
      if (state.mountController) state.syncRoute(true);
    }
    state.syncLayout();
  }

  function autoMount(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    const existing = win[UI_KEY];
    const projectId = projectFromLocation(win.location);
    const enabled = enabledRoute(win.location, options);
    if (!enabled || existing?.projectId !== projectId) existing?.destroy?.();
    if (!enabled || !doc?.body) return null;
    const state = createUI({ ...options, document: doc, window: win, deferMount: true });
    if (state) mountIfNeeded(state, doc, findRightSidebar(doc, state.deps.site));
    return state;
  }

  function installLifecycle(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc) return null;
    if (win[LIFECYCLE_KEY]) return win[LIFECYCLE_KEY];
    let queued = false;
    let frame = null;
    let destroyed = false;
    let observer = null;
    let themeObserver = null;
    let watchedBody = null;
    let retryTimer = null;
    let watchdog = null;
    let routeHref;
    const history = win.history;
    const restoreHistory = [];
    const enqueue = win.queueMicrotask || (callback => Promise.resolve().then(callback));
    const site = options.deps?.site || namespace.site;
    const clearRetry = () => {
      if (retryTimer != null) win.clearTimeout?.(retryTimer);
      retryTimer = null;
    };
    const pollHealth = () => {
      if (destroyed || queued) return;
      if (win.location?.href !== routeHref || doc.body !== watchedBody
        || (enabledRoute(win.location, options) && !isMountHealthy(win[UI_KEY], findRightSidebar(doc, site)))) scheduleMount();
    };
    const onDocumentClick = () => enqueue(pollHealth);
    const observeBody = () => {
      if (doc.body === watchedBody) return;
      observer?.disconnect();
      themeObserver?.disconnect();
      watchedBody = doc.body;
      if (!watchedBody || !win.MutationObserver) return;
      observer = new win.MutationObserver(records => {
        const host = win[UI_KEY]?.host;
        if (records.some(({ target }) => !host || target === host || (!target?.closest?.('#' + ROOT_ID)
          && !(target?.nodeType === 3 && host.contains(target))))) pollHealth();
      });
      observer.observe(watchedBody, { childList: true, subtree: true, attributes: true,
        attributeFilter: ['class', 'role', 'aria-label', 'aria-selected', 'style', 'hidden'] });
      themeObserver = new win.MutationObserver(() => {
        const state = win[UI_KEY];
        if (!destroyed && state?.settings.theme === 'auto') state.syncTheme();
      });
      const themeOptions = { attributes: true, attributeFilter: ['class', 'style', 'data-theme', 'data-bs-theme'] };
      if (doc.documentElement) themeObserver.observe(doc.documentElement, themeOptions);
      themeObserver.observe(watchedBody, themeOptions);
    };
    const mountAfterRender = () => {
      frame = null;
      queued = false;
      if (destroyed) return;
      routeHref = win.location?.href;
      observeBody();
      const state = autoMount({ ...options, document: doc, window: win });
      if (!enabledRoute(win.location, options) || isMountHealthy(state, findRightSidebar(doc, site))) clearRetry();
      else if (retryTimer == null) retryTimer = win.setTimeout?.(() => {
        retryTimer = null;
        scheduleMount();
      }, 250);
    };
    const scheduleMount = () => {
      if (queued || destroyed) return;
      queued = true;
      if (win.requestAnimationFrame) frame = win.requestAnimationFrame(mountAfterRender);
      else enqueue(mountAfterRender);
    };
    for (const name of ['pushState', 'replaceState']) {
      const original = history?.[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (...args) { const result = original.apply(this, args); scheduleMount(); return result; };
      history[name] = wrapped;
      restoreHistory.push(() => { if (history[name] === wrapped) history[name] = original; });
    }
    const events = ['popstate', 'hashchange'];
    for (const name of events) win.addEventListener?.(name, scheduleMount);
    const navigation = win.navigation;
    navigation?.addEventListener?.('navigatesuccess', scheduleMount);
    doc.addEventListener?.('click', onDocumentClick, true);
    doc.addEventListener?.('DOMContentLoaded', scheduleMount);
    doc.addEventListener?.('readystatechange', scheduleMount);
    if (typeof win.setInterval === 'function') watchdog = win.setInterval(pollHealth, 500);
    const onPageHide = event => { if (!event?.persisted) lifecycle.destroy(); };
    const lifecycle = { schedule: scheduleMount, destroy() {
      if (destroyed) return;
      destroyed = true;
      if (frame != null) win.cancelAnimationFrame?.(frame);
      observer?.disconnect();
      themeObserver?.disconnect();
      clearRetry();
      if (watchdog != null) win.clearInterval?.(watchdog);
      watchdog = null;
      for (const name of events) win.removeEventListener?.(name, scheduleMount);
      win.removeEventListener?.('pagehide', onPageHide);
      navigation?.removeEventListener?.('navigatesuccess', scheduleMount);
      doc.removeEventListener?.('click', onDocumentClick, true);
      doc.removeEventListener?.('DOMContentLoaded', scheduleMount);
      doc.removeEventListener?.('readystatechange', scheduleMount);
      restoreHistory.forEach(restore => restore());
      win[UI_KEY]?.destroy?.();
      if (win[LIFECYCLE_KEY] === lifecycle) win[LIFECYCLE_KEY] = null;
    } };
    win[LIFECYCLE_KEY] = lifecycle;
    win.addEventListener?.('pagehide', onPageHide);
    scheduleMount();
    return lifecycle;
  }

  const api = { ROOT_ID, createUI, autoMount, installLifecycle, reviewVersion, projectFromLocation, isStringsRoute,
    flowSentenceOptions };
  namespace.ui = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));
