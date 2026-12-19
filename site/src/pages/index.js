// SPDX-License-Identifier: GPL-3.0-or-later
import React, { useState } from 'react';
import Link from '@docusaurus/Link';
import Layout from '@theme/Layout';
import CodeBlock from '@theme/CodeBlock';
import videos from '@site/src/data/videos';
import styles from './index.module.css';

const github = 'https://github.com/everettjf/carryseed';

// A YouTube video that loads only when played: until then, its thumbnail and no YouTube request.
function Video({ id, title, vertical }) {
  const [playing, setPlaying] = useState(false);
  const poster = vertical ? 'oardefault' : 'hqdefault';
  return (
    <figure className={vertical ? `${styles.video} ${styles.vertical}` : styles.video}>
      <div className={styles.frame}>
        {playing ? (
          <iframe
            src={`https://www.youtube-nocookie.com/embed/${id}?autoplay=1&rel=0`}
            title={title}
            allow="autoplay; encrypted-media; picture-in-picture; fullscreen"
            allowFullScreen
          />
        ) : (
          <button type="button" className={styles.poster} onClick={() => setPlaying(true)} aria-label={`Play: ${title}`}>
            <img src={`https://i.ytimg.com/vi/${id}/${poster}.jpg`} alt="" loading="lazy" />
            <span className={styles.play} aria-hidden="true" />
          </button>
        )}
      </div>
      <figcaption>{title}</figcaption>
    </figure>
  );
}

// A Short goes beside the title; anything else is listed below it.
const heroVideo = videos[0]?.vertical ? videos[0] : null;
const listed = heroVideo ? videos.slice(1) : videos;

function Videos() {
  if (listed.length === 0) return null;
  const [first, ...rest] = listed;
  return (
    <section className={styles.section} id="videos">
      <h2>See it run</h2>
      <Video {...first} />
      {rest.length > 0 && (
        <div className={styles.videoGrid}>
          {rest.map((v) => (
            <Video key={v.id} {...v} />
          ))}
        </div>
      )}
    </section>
  );
}

const features = [
  {
    title: 'The real iPhone firmware',
    text: 'SpringBoard, the Lock Screen, system daemons and all 49 built-in apps, from Apple’s unmodified iOS 27.2.1, running natively on Apple Silicon. In an ordinary Mac app, signed and notarized: no SIP changes, no kernel extensions, no administrator password.',
  },
  {
    title: 'On your Mac’s GPU',
    text: 'iOS’s Metal runs on the Mac’s own Metal with nothing in between. Video plays and records through the Mac’s media engines.',
  },
  {
    title: 'Your own apps',
    text: 'Drop an unencrypted .ipa on the window to install it. A Mac window with touch, pinch, keyboard, buttons, sound, and (new in 0.6) landscape.',
  },
  {
    title: 'Packages and tweaks',
    text: 'Off until you turn it on: the Irisin package manager (Sileo on devices set up before 0.10) with Procursus packages, rootless or (new in 0.5) RootHide, and tweaks loaded with ElleKit, with RootHide only into the apps you pick.',
  },
  {
    title: 'An AI can operate it',
    text: 'Off until you turn it on: an agent such as Claude Code sees a device’s screen, reads its text, and taps, swipes and types in any language to do what you ask. You watch each action on the window, can stop it, and are asked before it pays, sends or deletes. One command, carryseed skill install, teaches your agent how.',
  },
  {
    title: 'A place to develop tweaks',
    text: 'New in 0.9: build a tweak on the Mac and one command puts it into iOS, restarts SpringBoard and tells you seven seconds later whether it loaded. A tweak that crashes SpringBoard is taken out again, and carryseed log reads what SpringBoard and apps print. By hand or by your agent: with the mtweak skill from Modern Tweaks (mtweak.dev), you open an app’s page and say what should change.',
  },
  {
    title: 'Developer tools on the device',
    text: 'New in 0.10: the open-source IDE Apelin builds a tweak inside iOS, and a terminal, a process viewer and a file manager install from Irisin. carryseed forward joins a port of the Mac to one in the device, so ssh and scp reach it, and carryseed crash says why a process died.',
  },
];

const compare = [
  ['', 'Carryseed', 'Xcode Simulator', 'vphone-cli'],
  ['Runs', 'iPhone firmware binaries', 'iOS built for macOS', 'the whole iPhone, its kernel too'],
  ['Installs iPhone .ipa builds', 'Yes', 'No, Simulator builds', 'Yes'],
  ['Mac protections (SIP, AMFI)', 'Stay on', 'Stay on', 'Loosened'],
  ['Kernel', 'Clean-room stand-in for XNU', 'macOS', 'Apple’s iOS kernel'],
];

const roadmap = [
  ['0.1.x', 'iOS boots on the Mac, the built-in apps work, your own .ipa apps install.'],
  ['0.2.x', 'The Mac’s GPU: Metal and OpenGL ES on the Mac’s GPU, video through VideoToolbox; app installing with a queue, uninstall and update.'],
  ['0.3.x', 'Metal straight to Metal: apps open about a quarter sooner and use less CPU; Safari videos play, camera recordings save.'],
  ['0.4', 'Packages and tweaks, the rootless way, off until you turn them on: Sileo with Procursus packages, tweaks in SpringBoard and apps, and a safe mode.'],
  ['0.5', 'RootHide packages, as a choice beside rootless, one at a time with a remove: tweaks go only into the apps you pick.'],
  ['0.6', 'Hardware and system interfaces: turn the phone to landscape, background apps closed when memory runs low, the network calls apps still missed, several iPhones side by side (0.6.3), an Apple Watch (0.6.4), the iPhone Duo, folded (0.6.6) and an iPad (0.6.7), with a faster boot and 120 Hz, a home window that lists them all (0.6.8), fixes from upstream iDroid (0.6.9), and a model list with the iPhone 14 Plus, iPhone 18 Pro and Pro Max (0.6.10), and an iPad Air (0.6.11).'],
  ['0.7', 'An AI that works your iPhone for you: through a local MCP server, off until you turn it on, an agent such as Claude Code sees a device’s screen, reads its text, and taps, swipes, types and opens apps.'],
  ['0.8', 'Visible and safe: the device’s window shows what the AI does and has a Stop button, Carryseed asks you before the AI pays, sends or deletes, you can keep apps from it, and it types in any language.'],
  ['0.9', 'A place to develop tweaks, without a jailbroken phone: build one on the Mac, one command puts it into a device and says whether SpringBoard loaded it, a crashing tweak is taken out again, and the logs and crash reports come to the Mac; on an iPhone Duo first.'],
  ['0.10', 'Developer tools on the device itself (current): Irisin is the package manager for new setups, the on-device IDE Apelin builds a tweak, a terminal, a process viewer and a file manager work, carryseed forward joins a port of the Mac to one in the device, and ssh reaches the OpenSSH package’s server (0.10.10).', true],
  ['0.11', 'Talk to it with the Mac’s own speech recognition, and a built-in assistant with your own API key.'],
  ['1.0', 'Stable: updates itself, iOS snapshots to go back to, and the fixable known issues fixed.'],
];

export default function Home() {
  return (
    <Layout description="Run unmodified iOS user space on an Apple Silicon Mac without CPU emulation.">
      <header className={styles.hero}>
        <div className={heroVideo ? `${styles.container} ${styles.heroGrid}` : styles.container}>
          <div>
          <h1 className={styles.title}>
            <img src="/favicon.svg" alt="" />
            Carryseed
          </h1>
          <p className={styles.tagline}>
            Run the user space of an unmodified iOS on an Apple Silicon Mac. No CPU emulation.
          </p>
          <div className={styles.actions}>
            <Link className="button button--primary button--lg" href={`${github}/releases/latest`}>
              Download for Mac
            </Link>
            <Link className="button button--secondary button--outline button--lg" to="/docs/">
              Read the guide
            </Link>
            <Link className={styles.star} href={github}>
              ★ Star on GitHub
            </Link>
          </div>
          <div className={styles.install}>
            <CodeBlock language="bash">brew install --cask everettjf/tap/carryseed</CodeBlock>
            <p>
              macOS 27 or later on Apple Silicon, 16 GB of memory recommended, about 40 GB of free disk. The first start
              downloads about 11 GB of firmware directly from Apple; later starts take seconds.
            </p>
          </div>
          </div>
          {heroVideo && <Video {...heroVideo} />}
        </div>
      </header>
      <main className={styles.container}>
        <Videos />
        <section className={styles.section}>
          <div className={styles.features}>
            {features.map((f) => (
              <div key={f.title} className={styles.feature}>
                <h3>{f.title}</h3>
                <p>{f.text}</p>
              </div>
            ))}
          </div>
        </section>
        <section className={styles.section} id="how-it-works">
          <h2>How it works</h2>
          <p>
            iPhones and Apple Silicon Macs share the arm64 architecture, so iOS code runs directly on your Mac’s CPU and
            only the kernel is replaced. Carryseed’s <code>ikernel</code> plays XNU inside a small Linux VM that ships in
            the app: every system call iOS makes is trapped and answered there. iOS’s Metal calls go over vsock to{' '}
            <code>gpu-host</code> on the Mac, which runs them on the Mac’s own Metal and draws straight into the window.
            Packages and tweaks run inside iOS, rootless from <code>/var/jb</code> or RootHide from a hidden folder.{' '}
            <Link to="/docs/how-it-works/">How it works</Link> and the{" "}
            <Link to="/docs/mac-architecture/">architecture</Link> are in the docs.
          </p>
          <a href="/diagrams/architecture.svg" title="Open the diagram at full size">
          <img
            className={styles.diagram}
            src="/diagrams/architecture.svg"
            width="1200"
            height="760"
            loading="lazy"
            alt="Carryseed.app on the Mac starts a Linux VM with libkrun. Inside it, unmodified iOS processes run natively; their system calls are trapped by seccomp and answered by ikernel, which plays XNU. Their Metal calls go over vsock to gpu-host on the Mac, which runs them on the Mac’s own Metal and shows the screen in the app’s window. Irisin, Procursus packages and ElleKit tweaks can run in iOS when turned on."
          />
          </a>
        </section>
        <section className={styles.section} id="compare">
          <h2>How it compares</h2>
          <div className={styles.tableWrap}>
            <table className={styles.table}>
              <thead>
                <tr>
                  {compare[0].map((h, i) => (
                    <th key={i} scope="col">
                      {h}
                    </th>
                  ))}
                </tr>
              </thead>
              <tbody>
                {compare.slice(1).map(([row, ...cells]) => (
                  <tr key={row}>
                    <th scope="row">{row}</th>
                    {cells.map((c, i) => (
                      <td key={i} data-label={compare[0][i + 1]}>
                        {c}
                      </td>
                    ))}
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
          <p className={styles.note}>
            Next to Xcode’s Simulator: the Simulator runs an app built for it, against the iOS frameworks built for the
            Mac, so it needs Xcode and the app’s source. Carryseed runs what an iPhone runs: the .ipa you would put on
            a phone, Apple’s own Home Screen and system apps as the firmware has them, and tweaks loaded into them.
            What the Simulator has and Carryseed lacks: Xcode’s debugger and Instruments, other iOS versions, and
            speed.
          </p>
          <p className={styles.note}>
            App Store apps are encrypted, so they don’t run. For day-to-day app development, the Simulator is still the
            better tool.
          </p>
        </section>
        <section className={styles.section} id="roadmap">
          <h2>Roadmap</h2>
          <ol className={styles.roadmap}>
            {roadmap.map(([v, text, current]) => (
              <li key={v} className={current ? styles.current : undefined}>
                <strong>{v}</strong>
                <span>{text}</span>
              </li>
            ))}
          </ol>
        </section>
        <section className={styles.section} id="thanks">
          <h2>Thanks to iDroid</h2>
          <p>
            Carryseed is an independent fork of <Link href="https://github.com/tiann/iDroid">iDroid</Link> by tiann and
            contributors, who built <code>ikernel</code>, <code>fwprep</code> and the Linux service Carryseed runs on.
            Bringing it to the Mac meant changes too large to go back upstream, so please{' '}
            <Link href={`${github}/issues`}>report Carryseed problems to Carryseed</Link>. Questions and ideas are welcome
            on <Link href="https://t.me/carryseed">Telegram</Link> and{' '}
            <Link href="https://discord.gg/qBrwsf8aF3">Discord</Link>.
          </p>
        </section>
      </main>
    </Layout>
  );
}
