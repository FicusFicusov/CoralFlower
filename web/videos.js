// SPDX-License-Identifier: GPL-3.0-only
// The module's address is the site root, including when loaded by /play/ or /videos/.
const base = new URL('./', import.meta.url);
const hashtagURL = 'https://www.youtube.com/hashtag/coralflower';
const score = (video) => (Number(video.likes) || 0) * 50 + (Number(video.views) || 0);
const ranked = (videos) => [...videos].sort((a, b) => score(b) - score(a));

function element(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function link(text, href, className = '', external = false) {
  const node = element('a', className, text);
  node.href = href;
  if (external) {
    node.target = '_blank';
    node.rel = 'noopener';
  }
  return node;
}

function invitation(mode) {
  const card = element('article', 'video-card video-card--cta');
  const motif = element('img', 'video-card__motif');
  motif.src = new URL('favicon.svg', base).href;
  motif.alt = '';
  motif.width = 56;
  motif.height = 56;
  motif.loading = 'lazy';
  card.append(
    motif,
    element('h3', 'video-card__title', 'Your video here'),
    element('p', '', 'Film a jam or a review with CoralFlower, add #CoralFlower and @ficusficusov, and we’ll feature it here.'),
    link(mode === 'main' ? 'How to get featured' : 'Get featured',
      new URL('videos/#featured', base).href, 'btn btn--secondary'),
  );
  return card;
}

// Native modal dialogs also keep the rest of the document inert while a video plays.
function createPlayer(mode) {
  const dialog = element('dialog', 'video-dialog');
  const title = element('h2', 'video-dialog__title');
  title.id = 'video-dialog-title';
  dialog.setAttribute('aria-labelledby', title.id);
  const close = element('button', 'btn btn--secondary video-dialog__close', 'Close ×');
  close.type = 'button';
  close.setAttribute('aria-label', 'Close video');
  const player = element('div', 'video-dialog__player');
  const links = element('div', 'video-dialog__links');
  const actions = element('div', 'video-dialog__actions');
  actions.append(
    element('p', '', 'Like what you hear?'),
    link('Install on your FM-1', mode === 'main' ? '#install' : '../#install', 'btn btn--primary'),
  );
  if (mode !== 'play') {
    actions.append(link('Try it in your browser', mode === 'main' ? 'play/' : '../play/', 'btn btn--secondary'));
  }
  dialog.append(close, player, title, links, actions);
  document.body.append(dialog);

  let returnTo;
  let previousOverflow;
  close.addEventListener('click', () => dialog.close());
  actions.addEventListener('click', (event) => {
    if (event.target.closest('a')) dialog.close();
  });
  dialog.addEventListener('click', (event) => {
    if (event.target !== dialog) return;
    const rect = dialog.getBoundingClientRect();
    if (event.clientX < rect.left || event.clientX > rect.right ||
        event.clientY < rect.top || event.clientY > rect.bottom) dialog.close();
  });
  dialog.addEventListener('cancel', (event) => {
    event.preventDefault();
    dialog.close();
  });
  dialog.addEventListener('keydown', (event) => {
    if (event.key === 'Escape') {
      event.preventDefault();
      dialog.close();
    }
    if (event.key !== 'Tab') return;
    const focusable = [...dialog.querySelectorAll('button, a[href], iframe')];
    const first = focusable[0], last = focusable[focusable.length - 1];
    if (event.shiftKey && document.activeElement === first) {
      event.preventDefault();
      last.focus();
    } else if (!event.shiftKey && document.activeElement === last) {
      event.preventDefault();
      first.focus();
    }
  });
  dialog.addEventListener('close', () => {
    player.replaceChildren(); // Destroying the iframe stops playback and its audio.
    document.body.style.overflow = previousOverflow;
    if (returnTo?.isConnected) returnTo.focus({ preventScroll: true });
  });

  return (video, trigger) => {
    returnTo = trigger;
    previousOverflow = document.body.style.overflow;
    title.textContent = video.title;
    dialog.classList.toggle('video-dialog--short', video.format === 'short');
    const start = Math.max(0, Number(video.start) || 0);
    links.replaceChildren(
      link(`by ${video.author} ↗`, video.author_url, '', true),
      link('Open on YouTube ↗', `https://www.youtube.com/watch?v=${video.id}&t=${start}s`, '', true),
    );
    const iframe = element('iframe');
    iframe.title = `${video.title} by ${video.author}`;
    iframe.allow = 'autoplay; encrypted-media; picture-in-picture; fullscreen';
    iframe.allowFullscreen = true;
    iframe.referrerPolicy = 'strict-origin-when-cross-origin';
    // This is the first and only place an external video resource is requested.
    iframe.src = `https://www.youtube-nocookie.com/embed/${video.id}?autoplay=1&start=${start}&rel=0`;
    player.replaceChildren(iframe);
    document.body.style.overflow = 'hidden';
    dialog.showModal();
    dialog.scrollTop = 0;
    close.focus({ preventScroll: true });
  };
}

function videoCard(video, tags, creator, openPlayer) {
  const card = element('article', 'video-card');
  card.dataset.videoId = video.id;
  card.classList.toggle('video-card--short', video.format === 'short');
  const media = element('div', 'video-card__media');
  const thumbnail = element('img', 'video-card__thumbnail');
  thumbnail.src = new URL(`videos/thumbs/${video.id}.jpg`, base).href;
  thumbnail.alt = `${video.title} by ${video.author}`;
  thumbnail.width = 480;
  thumbnail.height = 360;
  thumbnail.loading = 'lazy';
  thumbnail.decoding = 'async';
  const chips = element('div', 'video-card__tags');
  const tagKeys = new Set(video.tags);
  if (video.format === 'short') tagKeys.add('short');
  for (const tag of tagKeys) chips.append(element('span', 'video-chip', tags[tag] || tag));
  const glyph = element('span', 'video-card__glyph', '▶');
  glyph.setAttribute('aria-hidden', 'true');
  media.append(thumbnail, chips, glyph);
  const body = element('div', 'video-card__body');
  if (video.note) body.append(element('p', 'video-card__note', video.note));
  const heading = element('h3', 'video-card__title');
  const play = element('button', 'video-card__play', video.title);
  play.type = 'button';
  play.setAttribute('aria-label', `Play ${video.title} by ${video.author}`);
  play.setAttribute('aria-haspopup', 'dialog');
  play.addEventListener('click', () => openPlayer(video, play));
  heading.append(play);
  body.append(heading, link(`by ${video.author}`, video.author_url, 'video-card__author', true));
  if (creator) {
    const thanks = element('span', 'video-card__thanks');
    const heart = element('span', '', '♥');
    heart.setAttribute('aria-hidden', 'true');
    thanks.append(heart, ' Thank you');
    body.append(thanks);
  }
  card.append(media, body);
  return card;
}

async function copyToClipboard(text) {
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    const field = element('textarea');
    field.value = text;
    field.readOnly = true;
    field.style.cssText = 'position:fixed;inset:0 auto auto 0;opacity:0;pointer-events:none';
    const focused = document.activeElement;
    document.body.append(field);
    try {
      field.select();
      return document.execCommand('copy');
    } catch {
      return false;
    } finally {
      field.remove();
      focused?.focus({ preventScroll: true });
    }
  }
}

function setupCopy(root) {
  const status = root.querySelector('[data-video-copy-status]');
  for (const button of root.querySelectorAll('[data-video-copy]')) {
    const label = button.lastElementChild;
    const original = label.textContent;
    const text = button.dataset.videoCopy;
    let timer;
    button.hidden = false;
    button.addEventListener('click', async () => {
      const copied = await copyToClipboard(text);
      clearTimeout(timer);
      label.textContent = copied ? 'Copied' : original;
      const message = copied ? `Copied ${text}` : `Select and copy: ${text}`;
      status.textContent = message;
      if (copied) timer = setTimeout(() => {
        label.textContent = original;
        if (status.textContent === message) status.textContent = '';
      }, 2000);
    });
  }
}

function populate(root, data) {
  const mode = root.dataset.mode || 'videos';
  const creators = ranked(data.creators);
  const openPlayer = createPlayer(mode);
  const grid = root.querySelector('[data-video-grid="creators"]');
  const renderCreators = (filter = 'all') => {
    const filtered = creators.filter((video) => filter === 'all' || video.tags.includes(filter));
    const visible = filtered.slice(0, mode === 'main' ? 3 : mode === 'play' ? 4 : undefined);
    grid.replaceChildren(...visible.map((video) => videoCard(video, data.tags, true, openPlayer)));
    if (!visible.length) grid.append(element('p', 'video-empty', 'No videos in this category yet. Yours could be the first.'));
    grid.append(invitation(mode));
  };
  renderCreators();
  const filters = root.querySelector('[data-video-filters]');
  if (filters) {
    filters.hidden = false;
    for (const button of filters.querySelectorAll('[data-video-filter]')) {
      button.disabled = false;
      button.addEventListener('click', () => {
        for (const other of filters.querySelectorAll('[data-video-filter]')) {
          other.setAttribute('aria-pressed', String(other === button));
        }
        renderCreators(button.dataset.videoFilter);
      });
    }
  }
  const official = root.querySelector('[data-video-grid="official"]');
  if (official) official.replaceChildren(...ranked(data.official).map((video) => videoCard(video, data.tags, false, openPlayer)));
  const thanks = root.querySelector('[data-video-thanks]');
  if (thanks) {
    thanks.replaceChildren();
    const seen = new Set();
    for (const creator of creators) {
      if (seen.has(creator.author_url)) continue;
      if (seen.size) thanks.append(' · ');
      thanks.append(link(creator.author, creator.author_url, '', true));
      seen.add(creator.author_url);
    }
  }
  const elsewhere = root.querySelector('[data-video-elsewhere]');
  if (elsewhere) {
    elsewhere.replaceChildren(...ranked(data.elsewhere).map((item) => {
      const card = link('', item.url, 'video-elsewhere__card', true);
      card.append(element('span', 'video-elsewhere__title title', item.title),
        element('span', 'video-elsewhere__site muted', `${item.site} ↗`));
      return card;
    }));
  }
  const channel = root.querySelector('[data-video-channel]');
  if (channel) {
    channel.href = data.channel.url;
    root.querySelector('[data-video-channel-videos]').href = data.channel.url.replace(/\/$/, '') + '/videos';
  }
  const subscribe = root.querySelector('[data-video-subscribe]');
  if (subscribe) {
    subscribe.href = data.channel.subscribe;
    subscribe.target = '_blank';
    subscribe.rel = 'noopener';
  }
  root.dataset.videoState = 'ready';
}

const roots = [...document.querySelectorAll('[data-video-showcase]')];
for (const root of roots) setupCopy(root);
if (roots.length) {
  const listURL = new URL(roots[0].dataset.videoList || 'videos.json', base);
  fetch(listURL)
    .then((response) => {
      if (!response.ok) throw new Error(`Video list: HTTP ${response.status}`);
      return response.json();
    })
    .then((data) => { for (const root of roots) populate(root, data); })
    .catch(() => {
      for (const root of roots) {
        for (const grid of root.querySelectorAll('[data-video-grid]')) {
          const message = element('p', 'video-empty', 'The video list couldn’t load. ');
          message.append(link('Browse #CoralFlower on YouTube ↗', hashtagURL, '', true));
          grid.replaceChildren(message);
          if (grid.dataset.videoGrid === 'creators') {
            grid.append(invitation(root.dataset.mode));
          }
        }
        root.dataset.videoState = 'error';
      }
    })
    .finally(() => {
      if (roots.some(root => root.dataset.mode === 'videos')) {
        document.dispatchEvent(new Event('video-showcase-rendered'));
      }
    });
}
