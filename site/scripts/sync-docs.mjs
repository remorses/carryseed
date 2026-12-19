// SPDX-License-Identifier: GPL-3.0-or-later
// Copies the repository's Markdown documents into site/docs/ for Docusaurus, so the files under
// docs/ (and a few at the top) stay the one source: GitHub shows them as they are, and the
// website is built from the same text. Links between published documents become site links;
// links to anything else go to the file on GitHub. site/docs/ is generated: do not edit it.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const site = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const repo = path.dirname(site);
const out = path.join(site, 'docs');
const github = 'https://github.com/everettjf/carryseed';

// Repository file -> document id (its URL under /docs/), sidebar label and order.
export const pages = [
  { src: 'docs/user-guide.md', id: 'user-guide', label: 'User guide', slug: '/' },
  { src: 'docs/packages.md', id: 'packages', label: 'Packages & tweaks (Irisin)' },
  { src: 'docs/agents.md', id: 'agents', label: 'Agents (MCP)' },
  { src: 'docs/tweak-development.md', id: 'tweak-development', label: 'Developing tweaks' },
  { src: 'docs/device-tools.md', id: 'device-tools', label: 'Tools on the device' },
  { src: 'KNOWN-ISSUES.md', id: 'known-issues', label: 'Known issues', cut: "The rest of this file is iDroid's" },
  { src: 'tools/mac-panel/README.md', id: 'mac-app', label: 'The Mac app' },
  { src: 'docs/vm.md', id: 'build', label: 'Build Carryseed' },
  { src: 'docs/development.md', id: 'development', label: 'Development & debugging' },
  { src: 'docs/building.md', id: 'building', label: 'Building components' },
  { src: 'tests/abi/README.md', id: 'abi-tests', label: 'ABI tests' },
  { src: 'docs/how-it-works.md', id: 'how-it-works', label: 'How it works' },
  { src: 'docs/mac-architecture.md', id: 'mac-architecture', label: 'Architecture on the Mac' },
  { src: 'docs/architecture.md', id: 'architecture', label: 'ikernel internals (iDroid)' },
  { src: 'docs/mac-gpu.md', id: 'mac-gpu', label: 'The Mac GPU path' },
  { src: 'docs/metal-backend-plan.md', id: 'metal-backend', label: 'The Metal backend' },
  { src: 'CONTRIBUTING.md', id: 'contributing', label: 'Contributing' },
  { src: 'TRADEMARKS.md', id: 'trademarks', label: 'Trademarks' },
];

const byPath = new Map(pages.map((p) => [p.src, p]));

function rewrite(target, from) {
  if (/^([a-z]+:|#|\/)/i.test(target)) return target;
  const [file, frag] = target.split('#');
  const rel = path.posix.normalize(path.posix.join(path.posix.dirname(from), file));
  if (rel.startsWith('site/static/')) return '/' + rel.slice('site/static/'.length);
  const page = byPath.get(rel);
  if (page) return `/docs/${page.slug === '/' ? '' : page.id}${frag ? '#' + frag : ''}`;
  const kind = fs.existsSync(path.join(repo, rel)) && fs.statSync(path.join(repo, rel)).isDirectory() ? 'tree' : 'blob';
  return `${github}/${kind}/main/${rel}${frag ? '#' + frag : ''}`;
}

function convert(page) {
  let text = fs.readFileSync(path.join(repo, page.src), 'utf8');
  text = text.replace(/^<!--\s*SPDX-License-Identifier:[^>]*-->\n/, '');
  if (page.cut) {
    const at = text.indexOf(page.cut);
    if (at < 0) throw new Error(`${page.src}: "${page.cut}" not found`);
    text = text.slice(0, at).trimEnd() +
      `\n\nThe rest of [${page.src}](${github}/blob/main/${page.src}) is iDroid's, about its Android app.\n`;
  }
  // Links outside fenced code: [text](target) and ![alt](target).
  const parts = text.split(/(^```[\s\S]*?^```)/m);
  for (let i = 0; i < parts.length; i += 2) {
    parts[i] = parts[i].replace(/(!?\[[^\]]*\]\()([^)\s]+)(\))/g, (m, a, t, b) => a + rewrite(t, page.src) + b);
  }
  text = parts.join('');
  const front = ['---', `id: ${page.id}`, `sidebar_label: ${JSON.stringify(page.label)}`];
  if (page.slug) front.push(`slug: ${page.slug}`);
  front.push(`custom_edit_url: ${github}/edit/main/${page.src}`, '---', '');
  return front.join('\n') + text;
}

fs.rmSync(out, { recursive: true, force: true });
fs.mkdirSync(out, { recursive: true });
for (const page of pages) fs.writeFileSync(path.join(out, `${page.id}.md`), convert(page));
// The skills (skills/NAME/SKILL.md), for agents to fetch: /skills/NAME/SKILL.md on the site.
const skills = path.join(site, 'static', 'skills');
fs.rmSync(skills, { recursive: true, force: true });
fs.cpSync(path.join(repo, 'skills'), skills, { recursive: true });
console.log(`sync-docs: ${pages.length} documents into ${path.relative(repo, out)}/`);
