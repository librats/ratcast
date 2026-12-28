import { ArrowLeft } from "lucide-react";
import type { ReactNode } from "react";
import { REPO_URL } from "../lib/release";
import { Footer } from "./Footer";
import { Logo } from "./Nav";

/** When the policy last changed: change it with the text. */
export const PRIVACY_UPDATED = "December 28, 2026";

function Section({ title, children }: { title: string; children: ReactNode }) {
  return (
    <section className="mt-12">
      <h2 className="text-2xl font-semibold tracking-tight">{title}</h2>
      <div className="mt-4 space-y-4 text-fog/70 [&_a]:text-cyan [&_a]:underline-offset-4 [&_a:hover]:underline [&_li]:pl-1 [&_strong]:font-semibold [&_strong]:text-fog [&_ul]:list-disc [&_ul]:space-y-2 [&_ul]:pl-5">
        {children}
      </div>
    </section>
  );
}

/**
 * The privacy policy (/privacy), which Google Play asks an app that uses the microphone, the
 * camera and the screen to link to. Its facts are the app's: the permissions in
 * app/android/AndroidManifest.xml, the network librats reaches (the DHT's seeds, STUN, the
 * servers of RATCAST_SERVERS), what the data directory and the settings keep. Keep them true.
 */
export function Privacy() {
  return (
    <>
      <header className="flex justify-center px-4 pt-4">
        <nav className="flex w-full max-w-6xl items-center justify-between gap-4 px-4 py-2.5">
          <Logo href="/" />
          <a
            href="/"
            className="flex items-center gap-2 rounded-xl border border-white/10 px-3 py-1.5 text-sm text-fog/80 transition hover:border-white/20 hover:text-fog"
          >
            <ArrowLeft className="size-4" />
            Back to ratcast
          </a>
        </nav>
      </header>

      <main className="mx-auto max-w-3xl px-4 pt-16 pb-24 text-base leading-relaxed md:pt-24">
        <p className="font-mono text-xs uppercase tracking-[0.25em] text-cyan">Privacy policy</p>
        <h1 className="mt-4 text-4xl font-semibold tracking-tight text-balance md:text-5xl">
          Your call stays between you and the people in it.
        </h1>
        <p className="mt-5 text-sm text-fog/45">Last updated: {PRIVACY_UPDATED}</p>

        <p className="mt-8 text-lg text-pretty text-fog/70">
          This policy covers the ratcast app on Android, Windows, Linux and macOS, and this website. ratcast is free,
          open-source software made by the ratcast contributors. The app has no accounts, no ads, no analytics and no
          tracking, and its makers do not collect, sell or share your personal data through it. This website counts its
          visits with Google Analytics (see "This website" below). ratcast's{" "}
          <a href={REPO_URL} className="text-cyan underline-offset-4 hover:underline">
            source code
          </a>{" "}
          is public, so anyone can check what it does.
        </p>

        <Section title="What the app uses on your device">
          <p>ratcast asks only for what a call needs, and uses each thing only while you are in a call or a share:</p>
          <ul>
            <li>
              <strong>Microphone</strong>, so the others in the room hear you. You can mute it at any time. The sound is
              cleaned up (echo cancellation, noise suppression) on your device.
            </li>
            <li>
              <strong>Camera</strong>, only when you turn your camera on in a call.
            </li>
            <li>
              <strong>Screen and the sound of other apps</strong>, only when you start a share and choose what to
              show, in the system's own dialog or, on Windows and some Linux desktops, in ratcast's. Android shows
              that the screen is being shared until you stop.
            </li>
            <li>
              <strong>Network access</strong>, to connect to the others in the room, and to your friends and your
              other devices.
            </li>
            <li>
              <strong>A foreground service and its notification</strong>, so a call or a share goes on while the app is
              in the background; <strong>audio settings</strong>, to route the call's sound like a phone call;{" "}
              <strong>keeping the screen on</strong> while you watch.
            </li>
          </ul>
          <p>
            The app does not read your contacts, location or anything else on the device, and records a call only
            when you start a recording yourself: then what you hear and say in the room, with the share you watch or
            send, is written to a file on your device and nowhere else. It reads a file or a photo only when you send
            it in a room's chat — chosen, dropped on the window or pasted.
          </p>
        </Section>

        <Section title="What is sent, and to whom">
          <p>
            What you say, show and share — your voice, your camera, your screen, your chat messages and the name others
            see you by (on a computer, your user name there, unless you change it) — goes only to the other members of that room. It is <strong>encrypted end to end</strong>:
            connections use the Noise protocol, and every audio and video frame is also sealed with SFrame, with keys
            only the members have. Nobody else, including the makers of ratcast and any server along the way, can read
            it.
          </p>
          <p>
            Chat messages are kept in the memory of the members' apps while the room is open, so that whoever joins
            later sees the last hundred. They are not saved to disk.
          </p>
          <p>
            A file you send in the chat is not sent to everyone: the message carries its name, its size and, for an
            image, a small picture of it, and each member's app asks for the file itself — an image by itself, any
            other file when the member chooses to download it. It goes straight from a device in the room that has it,
            yours or that of a member who downloaded it, over the same encrypted connection. It stays where it is on
            your device; the app reads it only to send it to a member who asks while you are in the room.
          </p>
          <p>
            Who joins a room is up to you: anyone who has a room's link can join it, so share it only with people
            you want there.
          </p>
        </Section>

        <Section title="Friends, groups and your devices">
          <p>
            ratcast has no accounts. Who you are is a <strong>key made on your device</strong>, which nobody else has
            unless you give it: to another device of yours, by a link you make that you approve, or in a backup file
            you save. Your name, your friends, your groups and the requests between you are kept on your devices and
            passed only between them, encrypted, when they meet.
          </p>
          <ul>
            <li>
              The members of a room see your name, the public part of your key (as four characters beside your name)
              and a code that lets them ask to be your friend. Nobody becomes your friend unless you accept.
            </li>
            <li>
              Anyone you send your personal link to can ask to be your friend. You can make a new link at any time;
              the old one then stops working.
            </li>
            <li>
              While the app is running, it stays reachable for friend requests and your other devices: it connects to
              a ratcast server and is listed there under codes derived from your links, and it announces itself under
              the same codes in the public DHT, so that it can be found when no server is reached. The server and the
              DHT's devices see your IP address and those codes, not your name or your links: a code can
              only be worked out from a link. Your friends see whether you are online or in a room: your devices are
              listed at the server under a code only your friends can work out, and watch your friends' codes there.
              So a server knows which devices watch which codes, though not whose they are or anyone's name. Another
              such code, under which your friends call you, is in the DHT as well, for when no server is reached.
            </li>
            <li>
              A group is joined by its link, which anyone you send it to can open. Its members' devices keep its name
              and tell it to each other, encrypted, as they meet in its room. How many are in a group's room is seen
              the same way: the server counts the devices listed under a code only those with the group's link can
              work out. While someone is there, the members' devices meet theirs, and each device in the room tells
              them, encrypted, that it is there, by the name you gave, and whether it shares its screen. Members'
              devices tell each other which members they know, by the public part of their keys, so that when the
              group's maker resets its link the members are given the new one; whoever has only the old link is not.
            </li>
          </ul>
        </Section>

        <Section title="What the network sees">
          <p>
            ratcast connects devices directly to each other. Like any internet connection, that means some parties see
            your device's <strong>IP address</strong> and a random identifier the app makes for itself (its peer id;
            a new one for each room, so that one room is not tied to another by it), though never the content of a
            call:
          </p>
          <ul>
            <li>the other members of a room, whose apps connect to yours;</li>
            <li>
              the public distributed hash table (DHT), a network of other people's devices, through which rooms are
              found by a code worked out from their link, and your devices by those who have your links; the app joins it through well-known entry points such as{" "}
              <code className="font-mono text-sm">router.bittorrent.com</code>;
            </li>
            <li>
              public STUN servers (such as Google's <code className="font-mono text-sm">stun.l.google.com</code>), which
              tell the app the address the internet sees it at, and your router, which the app may ask to open a port;
            </li>
            <li>
              a ratcast server (by default <code className="font-mono text-sm">s1.ratcast.app</code>, run by the project, or
              one named in your settings or in a room's link), which helps devices behind strict networks meet and, when
              no direct path works, carries their encrypted traffic. It cannot decrypt what it carries. The project's
              servers work as one: each tells the others which codes are listed with it and at which IP addresses, so
              that people connected to different servers can meet. The app takes the list of them from the project,
              signed, and joins no other server by itself.
            </li>
          </ul>
          <p>These addresses are used only to make and keep the connection.</p>
        </Section>

        <Section title="What is kept on your device">
          <ul>
            <li>
              your personal key, and the identity key of the part of the app that stays in touch with your friends and
              devices, from which its peer id comes (a room's is made for that room and kept nowhere);
            </li>
            <li>your name, your friends and the friend requests between you;</li>
            <li>
              your groups: their names, their links (and the one before a reset), the public keys of the members
              known and, for a group you made, the key that renames it;
            </li>
            <li>the list of the project's servers;</li>
            <li>
              the last three rooms you left that others were in, to return to: their links, the names the others gave
              there and when you left (you can forget each one);
            </li>
            <li>
              your settings: the language, the microphone, speaker and camera you chose, the volume you set for each
              member (by their key), how your screen is shared (its resolution and frame rate) and, on a computer, the
              screen or window you last shared;
            </li>
            <li>
              the files of a room's chat: images others sent, and images you pasted, in the app's cache until you
              enter the next room; any other file you download, in your downloads folder, where it stays;
            </li>
            <li>
              the recordings you make: in your videos folder (a share with the room's sound) or your music folder (the
              sound alone), where they stay.
            </li>
          </ul>
          <p>
            These stay on your devices and are never sent to the makers of ratcast. On Android they are left out of
            the system's backups. Uninstalling the app, or clearing its data, deletes them all; a backup file you
            saved yourself stays where you put it.
          </p>
        </Section>

        <Section title="Updates">
          <p>
            The Android app is updated through the store or the package you installed; it does not check for updates
            itself. The Windows, Linux and macOS packages ask GitHub for the latest release every few hours and download
            it from there. On every system, opening "What's new" asks GitHub for the releases' notes. GitHub sees these as
            requests from your IP address (
            <a href="https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement">
              GitHub's privacy statement
            </a>
            ). You can turn the checks off in the app's settings.
          </p>
        </Section>

        <Section title="This website">
          <p>
            ratcast.app is a static site hosted on GitHub Pages. To show the latest release and the number of stars,
            your browser asks GitHub's public API, and GitHub, as the host, sees the requests your browser makes.
          </p>
          <p>
            To know how many people visit and what they look for, the home page and this one use{" "}
            <strong>Google Analytics</strong>, loaded through Google Tag Manager. It sets cookies (
            <code className="font-mono text-sm">_ga</code> and others whose names begin with it) that tell one browser
            from another, and sends Google the page you are on and the one you came from, what you do there (such as
            scrolling, downloads and links to other sites you click), your browser, system, screen size and language,
            and, from your IP address, roughly where you are. Google handles it under{" "}
            <a href="https://policies.google.com/privacy">its privacy policy</a>. You can block or delete these cookies
            in your browser, or install{" "}
            <a href="https://tools.google.com/dlpage/gaoptout">Google's opt-out add-on</a>; the site works the same
            without them.
          </p>
          <p>
            A link to a room (ratcast.app/r/#…) carries the room after the #, which your browser never sends to any
            server: the page reads it on your device only to open the app. The pages that open such links — a room's, a
            group's, a friend's, a device's — have no analytics.
          </p>
        </Section>

        <Section title="Children">
          <p>
            ratcast is not directed at children under 13, and its makers do not knowingly collect personal data from
            them.
          </p>
        </Section>

        <Section title="Your choices and deleting data">
          <p>
            There is no account, and the app sends nothing about you to the makers of ratcast, so there is nothing of
            it to request or delete on our side; the website's analytics cookies you can delete in your browser. You can refuse or withdraw the microphone and camera permissions in the system's
            settings at any time (the app then works without them), and remove everything the app keeps by uninstalling
            it or clearing its data.
          </p>
        </Section>

        <Section title="Changes">
          <p>
            If this policy changes, the new version is published on this page with a new date, and its history is
            public in the{" "}
            <a href={`${REPO_URL}/commits/main/website/src/components/Privacy.tsx`}>project's repository</a>.
          </p>
        </Section>

        <Section title="Contact">
          <p>
            Questions about privacy in ratcast: open an issue at{" "}
            <a href={`${REPO_URL}/issues`}>github.com/librats/ratcast/issues</a>.
          </p>
        </Section>
      </main>

      <Footer />
    </>
  );
}
