// sorcery-paratranz-review:module=50-ui-panel
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const ROOT_ID = 'sorcery-paratranz-review';
  const STYLE_ID = `${ROOT_ID}-style`;
  const UI_KEY = '__sorceryParaTranzReviewUI';
  const LIFECYCLE_KEY = '__sorceryParaTranzReviewLifecycle';
  const FILE_CACHE_SIZE = 2;
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const fileIdOf = row => row?.fileId ?? row?.file_id ?? row?.__fileId ?? row?.file?.id;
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
      --pt-motion-fast:120ms;--pt-motion-panel:180ms;--pt-motion-theme:200ms;
      --pt-motion-ease:cubic-bezier(.16,1,.3,1);--pt-motion-settle:cubic-bezier(.22,1.12,.36,1);
      box-sizing:border-box;position:relative;display:flex;flex-direction:column;flex:1 1 auto;
      width:100%;min-width:0;min-height:0;height:100%;max-height:100%;overflow:hidden;
      color:var(--pt-ink);background:var(--pt-panel);color-scheme:light;
      font:14px/1.55 system-ui,-apple-system,"Segoe UI","PingFang SC","Noto Sans SC",sans-serif;
      -webkit-font-smoothing:antialiased;text-rendering:optimizeLegibility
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
    #${ROOT_ID} button:not(.pt-flow-control):focus-visible,#${ROOT_ID} input:focus-visible,#${ROOT_ID} select:focus-visible{outline:2px solid var(--pt-accent);outline-offset:2px}
    #${ROOT_ID} .pt-icon-button,#${ROOT_ID} .pt-button-primary,#${ROOT_ID} .pt-button-secondary,#${ROOT_ID} .pt-button-tertiary{
      scale:1;transition:background-color var(--pt-motion-fast) var(--pt-motion-ease),border-color var(--pt-motion-fast) var(--pt-motion-ease),
      color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-ease),
      opacity var(--pt-motion-fast) var(--pt-motion-ease),scale var(--pt-motion-fast) var(--pt-motion-ease)
    }
    #${ROOT_ID} .pt-icon-button{display:inline-grid;place-items:center;width:28px;height:28px;padding:0;border:0;border-radius:7px;background:transparent;color:var(--pt-muted);font-size:16px;line-height:1}
    #${ROOT_ID} .pt-icon-button:is(:hover,:focus-visible,[aria-expanded="true"]){background:var(--pt-card);color:var(--pt-ink)}
    #${ROOT_ID} .pt-icon-button:active:not(:disabled){scale:.95}
    #${ROOT_ID} .pt-refresh-button{width:26px;height:26px;border-radius:50%;font-size:15px}
    #${ROOT_ID} .pt-refresh-button:disabled{opacity:.55;cursor:wait}
    #${ROOT_ID} .pt-state-icon{display:inline-block;line-height:1;rotate:0deg;transition:rotate var(--pt-motion-panel) var(--pt-motion-settle)}
    #${ROOT_ID} [data-action="settings"][aria-expanded="true"] .pt-state-icon{rotate:60deg}
    #${ROOT_ID} [data-action="manual-refresh"][aria-busy="true"] .pt-state-icon{animation:pt-spin .85s linear infinite}
    #${ROOT_ID} .pt-button-primary{display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:6px 13px;border:0;border-radius:7px;background:var(--pt-accent);color:var(--pt-accent-ink);font-size:12.5px;font-weight:600;line-height:1.35;box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-button-primary:hover:not(:disabled){background:var(--pt-accent-hover)}
    #${ROOT_ID} .pt-button-secondary{display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:6px 12px;border:1px solid var(--pt-line-strong);border-radius:7px;background:var(--pt-card-elevated);color:var(--pt-ink);font-size:12.5px;font-weight:500;line-height:1.35;box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-button-secondary:hover:not(:disabled){border-color:var(--pt-accent);color:var(--pt-accent);background:var(--pt-accent-soft)}
    #${ROOT_ID} .pt-button-tertiary{display:inline-flex;align-items:center;justify-content:center;gap:4px;padding:6px 10px;border:0;border-radius:7px;background:transparent;color:var(--pt-muted);font-size:12.5px;font-weight:500;line-height:1.35}
    #${ROOT_ID} .pt-button-tertiary:hover:not(:disabled){color:var(--pt-ink);background:color-mix(in srgb,var(--pt-ink) 6%,transparent)}
    #${ROOT_ID} .pt-button-primary:active:not(:disabled),#${ROOT_ID} .pt-button-secondary:active:not(:disabled){scale:.98}
    #${ROOT_ID} .pt-button-primary:disabled,#${ROOT_ID} .pt-button-secondary:disabled,#${ROOT_ID} .pt-button-tertiary:disabled{opacity:.42;cursor:default;box-shadow:none}
    #${ROOT_ID} .pt-head{position:sticky;top:0;z-index:7;display:flex;align-items:center;justify-content:space-between;gap:8px;flex:0 0 auto;padding:7px 10px;border-bottom:1px solid var(--pt-line);background:var(--pt-panel);transition:background-color var(--pt-motion-theme) var(--pt-motion-ease),border-color var(--pt-motion-theme) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-head-left,#${ROOT_ID} .pt-head-right{display:flex;align-items:center;gap:4px;min-width:0}
    #${ROOT_ID} .pt-title{font-size:13.5px;font-weight:650;letter-spacing:-.01em;line-height:1.35;color:var(--pt-ink);white-space:nowrap}
    #${ROOT_ID} .pt-flow-tools{position:relative;z-index:6;overflow:visible;display:flex;flex:0 0 auto;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:6px;padding:6px 10px;border-bottom:1px solid var(--pt-line);background:var(--pt-surface)}
    #${ROOT_ID} .pt-flow-tools>div{display:contents}
    #${ROOT_ID} .pt-settings{flex:0 0 auto;min-height:0;max-height:min(54dvh,460px);overflow-y:auto;overflow-x:hidden;padding:10px;border-bottom:1px solid var(--pt-line);background:var(--pt-surface);overscroll-behavior:contain;scrollbar-gutter:stable;transition:opacity var(--pt-motion-panel) var(--pt-motion-ease),transform var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-settings-groups{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,220px),1fr));gap:8px}
    #${ROOT_ID} .pt-settings-group{display:flex;flex-direction:column;gap:10px;min-width:0;margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card-elevated);box-shadow:var(--pt-shadow-sm)}
    #${ROOT_ID} .pt-settings-group-header{display:flex;align-items:center;justify-content:space-between;gap:8px;padding-bottom:6px;border-bottom:1px solid color-mix(in srgb,var(--pt-line) 70%,transparent)}
    #${ROOT_ID} .pt-settings-title{margin:0;font-size:12px;font-weight:700;letter-spacing:.02em;color:var(--pt-ink)}
    #${ROOT_ID} .pt-reset-group{display:inline-grid;place-items:center;width:22px;height:22px;padding:0;border-radius:6px;font-size:14px;line-height:1;rotate:0deg;transition:rotate var(--pt-motion-fast) var(--pt-motion-ease),color var(--pt-motion-fast) var(--pt-motion-ease),background-color var(--pt-motion-fast) var(--pt-motion-ease),opacity var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-reset-group:hover:not(:disabled){rotate:-45deg}
    #${ROOT_ID} .pt-reset-group:disabled{opacity:.26}
    #${ROOT_ID} .pt-settings-controls{display:flex;align-items:center;flex-wrap:wrap;gap:8px 12px;min-width:0}
    #${ROOT_ID} .pt-settings-stack{flex-direction:column;align-items:stretch;gap:8px}
    #${ROOT_ID} .pt-switch{display:inline-flex;align-items:center;gap:8px;min-width:0;max-width:100%;margin:0;font-size:12.5px;color:var(--pt-ink);cursor:pointer;user-select:none}
    #${ROOT_ID} .pt-switch input{appearance:none;-webkit-appearance:none;position:relative;flex:0 0 32px;width:32px;height:18px;margin:0;padding:0;border:0;border-radius:999px;vertical-align:middle;background:color-mix(in srgb,var(--pt-muted) 32%,var(--pt-card));cursor:pointer;transition:background-color var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-switch input::before{content:"";position:absolute;top:2px;left:2px;width:14px;height:14px;border-radius:50%;background:var(--pt-card-elevated);box-shadow:0 1px 3px rgba(0,0,0,.22);translate:0 0;transition:translate var(--pt-motion-panel) var(--pt-motion-settle)}
    #${ROOT_ID} .pt-switch input:checked{background:var(--pt-accent)}
    #${ROOT_ID} .pt-switch input:checked::before{translate:14px 0;background:#ffffff}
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
    #${ROOT_ID} mark{background:color-mix(in srgb,var(--slot-color) 11%,transparent);color:inherit;border-bottom:2px solid var(--slot-color);border-radius:3px 3px 1px 1px;padding:0 1px;transition:background-color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} mark[role="button"]{cursor:pointer}
    #${ROOT_ID} mark[role="button"]:hover{background:color-mix(in srgb,var(--slot-color) 20%,transparent)}
    #${ROOT_ID} mark[role="button"]:focus-visible{outline:2px solid var(--slot-color);outline-offset:1px}
    #${ROOT_ID} mark.is-current-entry{background:color-mix(in srgb,var(--slot-color) 28%,transparent);box-shadow:0 0 0 1px color-mix(in srgb,var(--slot-color) 42%,transparent);border-radius:3px}
    #${ROOT_ID} .pt-flow{position:relative;flex:1 0 auto;min-height:200px;margin:8px;border:1px solid var(--pt-line);border-radius:10px;overflow:hidden;background:var(--pt-surface)}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-head{padding:9px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-flow-tools{padding:7px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-settings{padding:12px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-card{margin:12px 16px 0;padding:14px 16px}
    #${ROOT_ID}[data-sorcery-popout-shell="true"] .pt-flow{margin:12px 16px 16px}
    #${ROOT_ID} .pt-writeback-actions{display:flex;align-items:center;flex-wrap:wrap;gap:8px;margin-top:8px;padding-top:8px;border-top:1px solid color-mix(in srgb,var(--pt-line) 75%,transparent)}
    #${ROOT_ID} .pt-writeback-dialog{position:fixed;inset:0;z-index:2147483600;display:flex;align-items:center;justify-content:center;padding:20px;background:var(--pt-scrim);backdrop-filter:blur(4px);-webkit-backdrop-filter:blur(4px);transition:opacity var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-dialog-content{position:relative;display:flex;flex-direction:column;width:min(46rem,100%);max-height:calc(100dvh - 40px);min-height:0;overflow:hidden;border:1px solid var(--pt-line);border-radius:14px;background:var(--pt-panel);color:var(--pt-ink);box-shadow:var(--pt-shadow-lg);transition:transform var(--pt-motion-panel) var(--pt-motion-ease),opacity var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-writeback-dialog-header{display:flex;align-items:center;justify-content:space-between;gap:12px;flex:0 0 auto;padding:12px 16px;border-bottom:1px solid var(--pt-line);background:var(--pt-panel)}
    #${ROOT_ID} .pt-writeback-dialog-title{margin:0;font-size:14.5px;font-weight:650;line-height:1.35;color:var(--pt-ink)}
    #${ROOT_ID} .pt-writeback-close{font-size:20px;line-height:1}
    #${ROOT_ID} .pt-writeback-dialog-scroll{flex:1 1 auto;min-height:0;overflow-y:auto;overflow-x:hidden;padding:12px 16px;overscroll-behavior:contain;scrollbar-gutter:stable}
    #${ROOT_ID} .pt-writeback-dialog-footer{display:flex;align-items:center;justify-content:flex-end;gap:8px;flex:0 0 auto;padding:10px 16px;border-top:1px solid var(--pt-line);background:var(--pt-surface)}
    #${ROOT_ID} .pt-writeback-status{margin-bottom:8px;font-size:12.5px;line-height:1.45;color:var(--pt-muted);white-space:pre-wrap}
    #${ROOT_ID} .pt-writeback-status:empty,#${ROOT_ID} .pt-writeback-preview:empty{display:none}
    #${ROOT_ID} .pt-writeback-assignments{display:block;margin-bottom:12px;overflow:visible;pointer-events:auto}
    #${ROOT_ID} .pt-writeback-preview{display:flex;flex-direction:column;gap:8px}
    #${ROOT_ID} .pt-writeback-update-card{margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card);white-space:pre-wrap;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-writeback-entry-label{display:block;margin-bottom:6px;padding-bottom:6px;border-bottom:1px solid color-mix(in srgb,var(--pt-line) 70%,transparent);font-size:11.5px;line-height:1.4;color:var(--pt-muted)}
    #${ROOT_ID} .pt-writeback-diff{display:grid;grid-template-columns:minmax(0,1fr) auto minmax(0,1fr);align-items:start;gap:8px;font-size:13.5px;line-height:1.5}
    #${ROOT_ID} .pt-writeback-before{color:var(--pt-muted)}
    #${ROOT_ID} .pt-writeback-arrow{color:var(--pt-muted);opacity:.7;user-select:none}
    #${ROOT_ID} .pt-writeback-after{color:var(--pt-accent);font-weight:500}
    #${ROOT_ID} .pt-writeback-diff [data-empty="true"]{font-style:italic;opacity:.65}
    #${ROOT_ID} .pt-writeback-outcome{margin:0;padding:8px 12px;border:1px solid var(--pt-line);border-radius:8px;background:var(--pt-card);font-size:13px;line-height:1.45}
    #${ROOT_ID} .pt-writeback-outcome[data-state="error"]{border-color:color-mix(in srgb,var(--pt-danger) 45%,transparent);background:var(--pt-danger-bg);color:var(--pt-danger)}
    #${ROOT_ID} .pt-assignment-ui{display:block;font-size:12.5px;color:var(--pt-muted);overflow:visible;pointer-events:auto}
    #${ROOT_ID} .pt-assignment-ui.pt-preselection-ui{position:relative;display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;align-items:stretch}
    #${ROOT_ID} .pt-preselection-ui[data-dragging="true"],#${ROOT_ID} .pt-preselection-ui[data-dragging="true"] *{cursor:grabbing!important;user-select:none}
    #${ROOT_ID} .pt-preselection-batch-heading,#${ROOT_ID} .pt-preselection-batch-progress,#${ROOT_ID} .pt-preselection-batch-nav,#${ROOT_ID} .pt-preselection-ui>.pt-preselection-error,#${ROOT_ID} .pt-preselection-ui>.pt-preselection-unmatched{grid-column:1/-1}
    #${ROOT_ID} .pt-preselection-batch-heading{display:flex;align-items:center;justify-content:space-between;gap:12px;min-width:0;padding:2px 0;color:var(--pt-ink);font-size:13px}
    #${ROOT_ID} .pt-preselection-batch-heading span{color:var(--pt-muted);font-size:12px;font-weight:500}
    #${ROOT_ID} .pt-preselection-batch-progress{height:4px;border-radius:999px;background:color-mix(in srgb,var(--pt-line-strong) 65%,transparent);overflow:hidden;font-size:0}
    #${ROOT_ID} .pt-preselection-batch-progress::before{content:"";display:block;width:calc(var(--pt-batch-progress,0) * 1%);height:100%;background:var(--pt-accent);border-radius:inherit;transition:width var(--pt-motion-panel) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-preselection-card{position:relative;display:flex;align-items:flex-start;gap:8px;min-width:0;margin:0;padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card-elevated);color:var(--pt-ink);box-shadow:var(--pt-shadow-sm);cursor:grab;touch-action:none;user-select:none;transition:border-color var(--pt-motion-fast) var(--pt-motion-ease),box-shadow var(--pt-motion-fast) var(--pt-motion-ease),opacity var(--pt-motion-fast) var(--pt-motion-ease)}
    #${ROOT_ID} .pt-preselection-ui>.pt-preselection-card{min-height:96px;align-items:stretch}
    #${ROOT_ID} .pt-preselection-card:hover{border-color:var(--pt-line-strong);box-shadow:var(--pt-shadow-md)}
    #${ROOT_ID} .pt-preselection-card[data-drop-target="true"]{border-color:var(--pt-accent);box-shadow:0 0 0 2px var(--pt-accent-ring)}
    #${ROOT_ID} .pt-preselection-card[data-dragging="true"]{opacity:.35;box-shadow:none}
    #${ROOT_ID} .pt-preselection-handle{flex:0 0 auto;touch-action:none;cursor:grab;user-select:none;padding:2px 4px;border:0;border-radius:5px;background:transparent;color:var(--pt-muted);font-size:16px;line-height:1}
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
    #${ROOT_ID} .pt-preselection-detail-leaf{min-width:0;padding:5px 8px;border:1px solid var(--pt-line);border-radius:6px;background:var(--pt-card);text-align:left;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-preselection-detail-leaf[data-language="en"]{color:var(--pt-muted);font-size:11.5px}
    #${ROOT_ID} .pt-preselection-detail-leaf[data-language="zh"]{background:var(--pt-card-elevated);color:var(--pt-ink);font-weight:600}
    #${ROOT_ID} button.pt-preselection-detail-leaf:hover:not(:disabled){border-color:var(--pt-accent);background:var(--pt-accent-soft)}
    #${ROOT_ID} .pt-preselection-nested-parent{display:flex;flex-direction:column;gap:10px}
    #${ROOT_ID} .pt-preselection-parent-card{padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-surface)}
    #${ROOT_ID} .pt-preselection-nested{margin-top:6px;padding:7px 9px;border:1px solid var(--pt-line);border-radius:7px;background:var(--pt-card)}
    #${ROOT_ID} .pt-preselection-error{display:block;padding:8px 10px;border:1px solid color-mix(in srgb,var(--pt-danger) 40%,transparent);border-radius:8px;background:var(--pt-danger-bg);color:var(--pt-danger)}
    #${ROOT_ID} .pt-preselection-unmatched{padding:10px 12px;border:1px solid var(--pt-line);border-radius:10px;background:var(--pt-card)}
    #${ROOT_ID} .pt-preselection-placeholder{position:absolute;margin:0;border:1.5px dashed var(--pt-accent);border-radius:10px;background:var(--pt-accent-soft);pointer-events:none}
    #${ROOT_ID} .pt-preselection-placeholder::before,#${ROOT_ID} .pt-preselection-placeholder::after{content:"";position:absolute;background:var(--pt-accent);opacity:0;transition:opacity .1s;pointer-events:none}
    #${ROOT_ID} .pt-preselection-placeholder::before{top:-8px;bottom:-8px;width:1px}
    #${ROOT_ID} .pt-preselection-placeholder::after{left:-8px;right:-8px;height:1px}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="start"]::before{left:0;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="center"]::before{left:50%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-x="end"]::before{left:100%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="start"]::after{top:0;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="center"]::after{top:50%;opacity:.35}
    #${ROOT_ID} .pt-preselection-placeholder[data-align-y="end"]::after{top:100%;opacity:.35}
    #${ROOT_ID} .pt-preselection-ghost{position:fixed;z-index:2147483640;margin:0;opacity:.92;scale:1.018;pointer-events:none!important;box-shadow:var(--pt-shadow-lg);max-height:160px;overflow:hidden;will-change:transform;cursor:grabbing}
    #${ROOT_ID} .pt-preselection-ghost *{pointer-events:none!important}
    .sorcery-layout-resize-handle{position:absolute;top:0;bottom:0;right:var(--pt-sidebar-right-width,320px);width:6px;z-index:5;cursor:col-resize;touch-action:none;background:transparent}
    .sorcery-layout-resize-handle::after{content:"";position:absolute;top:0;bottom:0;left:50%;width:2px;transform:translateX(-50%);background:transparent;transition:background-color 120ms ease}
    .sorcery-layout-resize-handle:hover::after,.sorcery-layout-resize-handle:focus-visible::after{background:color-mix(in srgb,#147a57 65%,transparent)}
    @keyframes pt-spin{to{rotate:360deg}}
    @starting-style{
      #${ROOT_ID} .pt-settings{opacity:0;transform:translateY(-6px)}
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
      #${ROOT_ID} *,#${ROOT_ID} *::before,#${ROOT_ID} *::after,.sorcery-layout-resize-handle::after{transition:none!important;animation:none!important}
      #${ROOT_ID} button:active{scale:1!important}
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

  function findRow(index, query, core) {
    if (!index || !query) return null;
    if (index.rowPos?.has(query)) return query;
    const wanted = core.rowIdentity(query);
    const file = fileIdOf(query);
    const byId = wanted.id ? index.byId.get(wanted.id) : null;
    const values = byId || (wanted.key ? index.byKey.get(wanted.key) : index.keylessByOccurrence?.get(wanted.index));
    const matches = (Array.isArray(values) ? values : values ? [values] : []).filter(row => {
      const actual = core.rowIdentity(row);
      const otherFile = fileIdOf(row);
      if (file != null && otherFile != null && String(file) !== String(otherFile)) return false;
      if (wanted.id && actual.id && actual.id !== wanted.id) return false;
      if (wanted.key && actual.key !== wanted.key) return false;
      if (wanted.original && actual.original.trim() !== wanted.original.trim()) return false;
      if (wanted.index !== null && actual.index !== null && actual.index !== wanted.index) return false;
      return !wanted.route || !actual.route || core.routeKey(actual.route) === core.routeKey(wanted.route);
    });
    return matches.length === 1 ? matches[0] : null;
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

  // Keep shared row references when moving the current sentence to the pop-out.
  function packFlowSentence(sentence) {
    if (!sentence) return null;
    const rows = [];
    const refs = new Map();
    const context = value => value && typeof value === 'object' ? ({
      sourceExpression: value.sourceExpression, fullSentence: value.fullSentence, slotLabels: value.tokens,
      slots: value.slots?.map(slot => ({ label: slot.token, expression: slot.expression })),
    }) : value;
    const ref = row => {
      if (!row) return -1;
      if (!refs.has(row)) {
        const { id, key, original, index, route, physical } = namespace.core.rowIdentity(row);
        refs.set(row, rows.length);
        rows.push({ id, key, original, stage: row.stage, rowIndex: index ?? undefined, logicalRoute: route,
          __file: route || !fileIdOf(row) ? physical : '',
          __fileId: fileIdOf(row), translation: translationOf(row), context: context(row.context), __ptContext: context(row.__ptContext) });
      }
      return refs.get(row);
    };
    const pack = value => ({ kind: value.kind, version: value.version, source: value.source, translation: value.translation,
      displayTemplate: value.displayTemplate, opaqueDisplay: value.opaqueDisplay, expandedTarget: value.expandedTarget,
      englishComplete: value.englishComplete, chineseComplete: value.chineseComplete, sourceTemplate: value.sourceTemplate,
      targetTemplate: value.targetTemplate, context: context(value.context), row: ref(value.row), members: (value.rows || []).map(ref),
      slotBindings: (value.slotBindings || []).map(binding => ({ label: binding.token, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: (binding.rows || []).map(ref),
        children: (binding.childBodies || []).map(ref), paths: [...(binding.childBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        targetPaths: [...(binding.childTargetBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        bindings: [...(binding.childBindings || [])].map(([row, child]) => [ref(row), pack(child)]),
      })),
    });
    return { value: pack(sentence), rows };
  }

  function unpackFlowSentence(snapshot) {
    if (!snapshot?.value) return null;
    const context = value => value && typeof value === 'object' ? ({ ...value, tokens: value.slotLabels,
      slots: value.slots?.map(slot => ({ token: slot.label, expression: slot.expression })) }) : value;
    const rows = snapshot.rows.map(row => ({ ...row, context: context(row.context), __ptContext: context(row.__ptContext) }));
    const unpack = value => ({ ...value, context: context(value.context), row: rows[value.row], rows: value.members.map(index => rows[index]),
      slotBindings: value.slotBindings.map(binding => ({ token: binding.label, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: binding.rows.map(index => rows[index]),
        childBodies: binding.children.map(index => rows[index]), childBodyPaths: new Map(binding.paths.map(([index, path]) => [rows[index], path])),
        childTargetBodyPaths: new Map(binding.targetPaths.map(([index, path]) => [rows[index], path])),
        childBindings: new Map(binding.bindings.map(([index, child]) => [rows[index], unpack(child)])),
      })),
    });
    return unpack(snapshot.value);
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
    host.id = ROOT_ID;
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
        <button class="pt-icon-button pt-popout-button" type="button" data-action="open-popout" title="独立窗口" aria-label="独立窗口">↗</button>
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
      <div class="pt-flow" data-field="flow"></div></div>`;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const english = field('sentence');
    const chinese = field('translation');
    const graph = field('flow');
    const graphTools = field('flow-tools');
    const panelStatus = field('fallback-status');
    const body = host.querySelector('.pt-body');
    const state = { window: win, host, deps, settings, rows: [], fileCache: new Map(), activeRow: null, activeSentence: null,
      resolvedRow: null, loadedFile: null, loadingFile: null, requestSerial: 0, error: '', tokenStatus: '', destroyed: false };
    win[UI_KEY] = state;
    let entry = null;
    let request = null;
    let inventory = null;
    let stopCurrent = null;
    let observing = false;
    let lastRenderKey = null;
    let lastFlowSentence = null;
    let lastFlowMode = '';
    let complete = null;
    let targets = new WeakMap();
    let highlighted = [];
    let shownRow = null;
    let markNodes = new Map();
    let liveEdit = null;
    let layoutSession = null;
    let popoutChild = null;
    let publishedSentence = null;
    const activeFile = () => String(site?.currentFileId?.(win.location) ?? fileIdOf(state.activeRow) ?? state.loadedFile ?? '');
    const setStatus = () => {
      settingsController.setApiStatus(state.error || state.tokenStatus, state.error);
      const message = state.error || (state.loadingFile ? '正在读取当前文件…' : '');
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

    function paint(element, value, language) {
      if (!element) return;
      const model = state.flowController?.model;
      const leaves = model?.languageLeaves?.[language] || [];
      const chunks = [];
      let leafIndex = 0;
      function walk(node) {
        if (node.type === 'sequence') { node.children.forEach(walk); return; }
        if (node.type === 'choice' || node.type === 'branch') {
          const fence = node.type === 'branch' ? '{{' : '{';
          chunks.push(fence);
          node.options.forEach((branch, index) => { if (index) chunks.push('|'); walk(branch); });
          chunks.push(fence.replaceAll('{', '}'));
          return;
        }
        const leaf = leaves[leafIndex++];
        const text = node.type === 'token' ? `⟦${node.value}⟧` : String(node.value ?? '');
        chunks.push(leaf?.templateToken ? { text, leaf } : text);
      }
      if (model?.[language] && leaves.length) walk(model[language]);
      const rendered = chunks.map(chunk => typeof chunk === 'string' ? chunk : chunk.text).join('');
      if (!chunks.some(chunk => typeof chunk !== 'string') || rendered.trim() !== value.trim()) {
        element.textContent = value;
        return;
      }
      // The sentence retains the authored boundary whitespace even when its
      // flow template uses a different amount of padding.
      const keepBoundary = rendered === value;
      const start = keepBoundary ? 0 : rendered.length - rendered.trimStart().length;
      const end = keepBoundary ? rendered.length : rendered.trimEnd().length;
      let offset = 0;
      const nodes = chunks.map(chunk => {
        const raw = typeof chunk === 'string' ? chunk : chunk.text;
        const text = raw.slice(Math.max(start - offset, 0), Math.max(end - offset, 0));
        offset += raw.length;
        if (typeof chunk === 'string' || !text) return text;
        const { leaf } = chunk;
        const mark = doc.createElement('mark');
        mark.textContent = text;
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
        return mark;
      });
      if (keepBoundary) element.replaceChildren(...nodes);
      else element.replaceChildren(value.match(/^\s*/)[0], ...nodes, value.slice(value.trimEnd().length));
    }

    function highlight() {
      const { resolvedRow: row, activeSentence: sentence, flowController } = state;
      if (row && sentence && flowController?.model && !targets.has(row)) {
        targets.set(row, sentences.flowTargetForRow?.(sentence, row, flowController.model, sentence.rows, settings.flowLanguage));
      }
      const target = row && targets.get(row);
      state.flowController?.highlightCurrent?.(target?.paths || []);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', false);
      highlighted = (target?.paths || []).map(path => markNodes.get(path)).filter(Boolean);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', true);
    }

    function render() {
      if (state.destroyed) return;
      setStatus();
      const sentence = state.activeSentence;
      const viewChanged = lastRenderKey !== sentence || !complete;
      if (viewChanged) {
        targets = new WeakMap();
        lastRenderKey = sentence;
        complete = sentence ? sentences.completeSentenceView(sentence) : { english: '等待当前词条', chinese: '' };
        writeback.show(sentence, complete.chinese);
      }
      if (graph && graph.hidden === settings.flowEnabled) graph.hidden = !settings.flowEnabled;
      if (graphTools && graphTools.hidden === settings.flowEnabled) graphTools.hidden = !settings.flowEnabled;
      const theme = host.dataset.theme;
      const mode = core.compositeKey(settings.flowLanguage, theme);
      let flowChanged = false;
      if (graph && sentence && settings.flowEnabled && (lastFlowSentence !== sentence || lastFlowMode !== mode)) {
        const input = flowSentenceOptions(sentence, complete);
        const graphOptions = { mode: settings.flowLanguage, theme, externalVerticalScroll: true, externalScrollElement: body,
          languageControlsHost: field('flow-language-controls'), navigationControlsHost: field('flow-navigation-controls'),
          onModeChange(language) {
            if (settings.flowLanguage === language) return;
            if (readOnly) settings.flowLanguage = language;
            else Object.assign(settings, settingsApi.saveSettings({ ...settings, flowLanguage: language }));
            lastFlowMode = core.compositeKey(language, host.dataset.theme);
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
      } else if ((!sentence || !settings.flowEnabled) && state.flowController) {
        state.flowController.destroy?.();
        state.flowController = null;
        lastFlowSentence = null;
        targets = new WeakMap();
      }
      if (viewChanged || (flowChanged && !markNodes.size)) {
        markNodes = new Map();
        paint(english, complete.english, 'english');
        if (!writeback.editable) paint(chinese, complete.chinese, 'chinese');
      }
      if (viewChanged || shownRow !== state.resolvedRow || flowChanged) highlight();
      shownRow = state.resolvedRow;
      publishPopout();
    }

    function fallback(row) {
      return { kind: 'fallback', source: core.rowIdentity(row).original, translation: translationOf(row), row, rows: [row] };
    }

    function select() {
      const row = state.resolvedRow = findRow(entry?.fastIndex, state.activeRow, core);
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
          if (!inventory || options.force) inventory = Promise.resolve(api.files?.()).catch(() => []);
          const fetchOptions = { signal, force: Boolean(options.force) };
          const first = api.fileStrings(fileId, fetchOptions);
          let group = [];
          const groupRows = inventory.then(files => {
            if (request !== work || state.destroyed || !routes) return first;
            group = routes.siblingFiles(files, fileId);
            return routes.loadFileGroup(api, fileId, first, files, { ...fetchOptions, siblings: group });
          });
          const [, rows] = await Promise.all([first, groupRows]);
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          if (!Array.isArray(rows)) throw new Error('无法读取当前文件');
          const ids = new Set([fileId, ...group.map(file => String(file.id ?? file.file_id ?? file.fileId))]);
          if (cached) state.fileCache.delete(cached);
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
      if (event.state === 'loading-file') { const file = activeFile(); if (file) void loadFile(file); return; }
      const previous = state.activeRow;
      state.activeRow = row;
      if (!core.sameRow(previous, row)) { liveEdit = null; writeback.selectionChanged(); }
      if (!row) { select(); return; }
      const file = activeFile();
      const live = typeof row.translation === 'string' || typeof row.translated === 'string';
      if (event.reason === 'editor-change' && live) liveEdit = { fileId: file, row, translation: translationOf(row) };
      if (file && file !== state.loadedFile) { void loadFile(file); return; }
      const resolved = findRow(entry?.fastIndex, row, core);
      if (liveEdit?.row === row && resolved) patch(resolved, liveEdit.translation);
      select();
    }

    function onSetting(key) {
      for (const language of ['english', 'chinese']) {
        const element = host.querySelector(`[data-complete-language="${language}"]`);
        if (element) element.hidden = !settings[language === 'english' ? 'showEnglishSentence' : 'showChineseSentence'];
      }
      host.dataset.theme = themeOf(doc, settings.theme, win);
      if (readOnly && doc.documentElement?.dataset) doc.documentElement.dataset.theme = host.dataset.theme;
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
      const sidebar = doc.querySelector?.('.sidebar-right');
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

    function begin() {
      if (observing || readOnly || state.destroyed) return;
      observing = true;
      stopCurrent = site?.subscribeCurrent?.(onCurrent, { document: doc })
        || site?.onSentenceChange?.(onCurrent, { document: doc, raw: true });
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
        popoutChild.stateFromParent(packFlowSentence(publishedSentence), key, childSettings);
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
    state.stateFromParent = (snapshot, key, viewSettings) => {
      if (!readOnly) return;
      state.activeSentence = unpackFlowSentence(snapshot);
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
    state.syncLayout = syncLayout;
    state.syncTheme = () => onSetting('theme');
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
        state.mountController = site.mountPanel({ document: doc, element: host, reference: options.reference, onShow: begin });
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

  function autoMount(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    const existing = win[UI_KEY];
    if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
      existing?.destroy?.();
      return null;
    }
    if (!doc?.body) return null;
    const site = options.deps?.site || namespace.site;
    const sidebar = doc.querySelector?.('.sidebar-right');
    const connected = node => Boolean(node && (sidebar?.contains?.(node) ?? doc.body.contains?.(node) ?? node.isConnected));
    if (existing && !existing.destroyed) {
      if (connected(existing.host) && (!existing.mountController?.tab || connected(existing.mountController.tab))) {
        existing.syncLayout();
        existing.syncTheme();
        return existing;
      }
      existing.destroy();
    }
    const reference = site?.findTabReference?.(doc, sidebar);
    if (!reference) return null;
    return createUI({ ...options, document: doc, window: win, reference });
  }

  function installLifecycle(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc) return null;
    if (win[LIFECYCLE_KEY]) return win[LIFECYCLE_KEY];
    let queued = false;
    let destroyed = false;
    let observer = null;
    const history = win.history;
    const restoreHistory = [];
    const schedule = () => {
      if (queued || destroyed) return;
      queued = true;
      const enqueue = win.queueMicrotask || (callback => Promise.resolve().then(callback));
      enqueue(() => {
        queued = false;
        if (destroyed) return;
        if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
          observer?.disconnect();
          observer = null;
          autoMount({ ...options, document: doc, window: win });
          return;
        }
        if (!observer && doc.documentElement && win.MutationObserver) {
          observer = new win.MutationObserver(records => {
            const mounted = win[UI_KEY];
            const sidebar = mounted?.host?.closest?.('.sidebar-right');
            if (!mounted || !sidebar || !mounted.host.isConnected || mounted.mountController?.tab?.isConnected === false
              || records.some(record => record.type === 'attributes'
                && (record.target === doc.body || record.target === doc.documentElement))) schedule();
          });
          observer.observe(doc.documentElement, { childList: true, subtree: true, attributes: true,
            attributeFilter: ['class', 'role', 'data-theme', 'data-bs-theme'] });
          if (doc.body) observer.observe(doc.body, { attributes: true, attributeFilter: ['style'] });
        }
        autoMount({ ...options, document: doc, window: win });
      });
    };
    for (const name of ['pushState', 'replaceState']) {
      const original = history?.[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (...args) { const result = original.apply(this, args); schedule(); return result; };
      history[name] = wrapped;
      restoreHistory.push(() => { if (history[name] === wrapped) history[name] = original; });
    }
    const events = ['popstate', 'hashchange'];
    for (const name of events) win.addEventListener?.(name, schedule);
    doc.addEventListener?.('DOMContentLoaded', schedule);
    doc.addEventListener?.('readystatechange', schedule);
    const lifecycle = { schedule, destroy() {
      destroyed = true;
      observer?.disconnect();
      for (const name of events) win.removeEventListener?.(name, schedule);
      doc.removeEventListener?.('DOMContentLoaded', schedule);
      doc.removeEventListener?.('readystatechange', schedule);
      restoreHistory.forEach(restore => restore());
      win[UI_KEY]?.destroy?.();
      if (win[LIFECYCLE_KEY] === lifecycle) win[LIFECYCLE_KEY] = null;
    } };
    win[LIFECYCLE_KEY] = lifecycle;
    schedule();
    return lifecycle;
  }

  const api = { ROOT_ID, createUI, autoMount, installLifecycle, reviewVersion, projectFromLocation, isStringsRoute,
    flowSentenceOptions, packFlowSentence, unpackFlowSentence };
  namespace.ui = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));
