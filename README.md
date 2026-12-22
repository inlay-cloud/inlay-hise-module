[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

# Inlay HISE Module

Inlay is a licensing and activation service for commercial audio plugins built with JUCE or HISE.

Customers activate by signing in through the browser, activated plugins work offline, and licenses are issued automatically from your store, for a flat subscription fee with no commission on sales.

This repository is the HISE Script module for plugin developers who sell their plugins.

- [Website and pricing](https://inlay.cloud)
- [Documentation](https://inlay.cloud/docs/)
- [Example projects](#examples)
- [Demo video](https://www.youtube.com/watch?v=g6DFO9NFAmE)
- [Inlay Console](https://console.inlay.cloud) (production) and [Inlay Console dev](https://console-dev.inlay.cloud) (sandbox for trying things out, no subscription required)

## What you get

- Activation by signing in through the browser.
- Offline use after activation, while the locally validated access token has not expired.
- A ready-made activation UI (`InlayUi`), or your own UI on top of `InlayUnlocker`.
- Device limits per license.
- Update notifications for your users.
- Protection of paid expansions, each licensed separately.

## How it works

1. A customer buys your plugin. Inlay issues the license automatically from your store (Stripe, Paddle, FastSpring, Payhip, Gumroad, Shopify or WooCommerce), or you create a license or license keys in the Console.
2. The customer clicks **Activate** in the plugin and signs in through the browser.
3. The plugin detects that the sign-in is complete, stores a signed access token and unlocks.
4. The plugin validates the token locally on startup, so it works offline until the token expires. When online, it refreshes access in the background.

## Quick start

### Requirements

- A HISE project, with HISE built from the [`develop` branch](https://github.com/christophhart/HISE/tree/develop) (the official release builds are outdated).
- Windows or macOS. Linux has not been tested.
- An internet connection for the first activation.

### 1. Set up the product in the Console

Sign in to [Inlay Console](https://console.inlay.cloud), create a company and add a product. Open **Project setup guide** for the product and copy its product ID and public key. Start a free trial or a subscription if the Console asks for it.

The dev Console is a separate sandbox environment that does not require a subscription. Its product IDs and public keys work only with the dev API, so set `apiUrl` to `https://api-dev.inlay.cloud` in step 3. With the production Console, leave `apiUrl` unset.

### 2. Add the module

Add the `dist` branch as a Git submodule in your HISE project folder:

```sh
git submodule add --branch dist https://github.com/inlay-cloud/inlay-hise-module.git Scripts/Inlay
```

Without Git, download `Inlay.zip` from [GitHub Releases](https://github.com/inlay-cloud/inlay-hise-module/releases) and unpack it into `Scripts/Inlay`. See [installation](docs/module-overview.md#installation) for other options.

### 3. Create the unlocker

The code in steps 3 to 5 goes into your interface script, in this order:

```javascript
include("Inlay/Unlocker.js");
include("Inlay/Ui.js"); // The ready-made activation UI.

Content.makeFrontInterface(1000, 700);

// Build your interface here.

const var unlocker = InlayUnlocker.create({
    productId: "YOUR_INLAY_PRODUCT_ID",
    publicKey: "YOUR_COMPANY_PUBLIC_KEY",
    // apiUrl: "https://api-dev.inlay.cloud" // dev Console only
});
```

### 4. Show the activation screen

Create `InlayUi` after the rest of your interface, so that it covers your controls. It shows itself while the plugin is locked and hides once it is unlocked:

```javascript
InlayUi.create(unlocker);
```

### 5. Protect the audio

The activation screen blocks the interface, but it does not protect audio or MIDI processing. For a plugin with one stereo output, mute it until activation:

1. In HISE, open the FX chain of the Master Chain. Add a **Simple Gain** as the last effect, after any reverb or delay. Rename it `ActivationGain` and leave it enabled.
2. Add this code below `InlayUi.create(unlocker);`, immediately above the `unlocker.startup();` call. The block ends with that call:

```javascript
const var ActivationGain = Synth.getEffect("ActivationGain");
ActivationGain.setAttribute(ActivationGain.Gain, -100);

unlocker.statusBroadcaster.addListener(
    "ActivationGainListener",
    "Update output gain when activation changes",
    function(status)
    {
        ActivationGain.setAttribute(ActivationGain.Gain,
            status == InlayUnlocker.STATUS_UNLOCKED ? 0 : -100);
    }
);

unlocker.startup(); // Keep this last, after the UI and all listeners.
```

In MIDI callbacks and before loading protected content, check `unlocker.isLocked()`.

### 6. Check it with a test license

1. In the Console, open **Licenses** and create a license for your own email and the product.
2. Compile the script in HISE. The plugin shows the activation screen and produces no sound.
3. Click **Activate** and sign in with the same email. The plugin unlocks.

To return to the locked state, call `unlocker.logout()`, for example from a button in your interface.

## Examples

Both are HISE projects in this repository. To open one, load an XML file from its `XmlPresetBackups` folder in HISE.

| Example | What it shows |
| --- | --- |
| [Basic Synth](examples/BasicSynth) | An instrument with its own UI: the activation screen over it, muted output while locked, the signed-in email and logout. |
| [Expansion Tutorial](examples/ExpansionTutorial/README.md) | Paid expansions: locked expansions in the selector, an unlock dialog, and no content loaded until access is granted. |

Before trying them with your account, replace the product IDs, public keys and API URLs in `Scripts/InlayIntegration.js`: the HISE editor uses the first configuration there, an exported plugin the second. The Expansion Tutorial also needs your subproduct IDs in `Expansions/*/expansion_info.xml`.

`Scripts/Inlay` in each example is a symbolic link to `src/`. If Git on Windows did not create the link, run `scripts/install-as-copy.sh examples/BasicSynth` (or `examples/ExpansionTutorial`) in Git Bash.

## Documentation

- [Module overview and API reference](docs/module-overview.md), also [on the website](https://inlay.cloud/docs/integrating-inlaymodule-in-hise/): custom UI, access lifecycle, app updates.
- [Expansion protection guide](docs/expansions-protection-guide.md), also [on the website](https://inlay.cloud/docs/protecting-hise-expansions-with-inlaymodule/).
- [Data sent to the Inlay backend](docs/privacy-data.md) and the [privacy notice](https://inlay.cloud/privacy).

## Support, security and license

- Bugs and integration questions: [GitHub issues](https://github.com/inlay-cloud/inlay-hise-module/issues) or info@inlay.cloud.
- Security issues and activation bypasses: report privately, see [SECURITY.md](SECURITY.md).
- Building and testing this repository: [CONTRIBUTING.md](CONTRIBUTING.md).
- The module is licensed under the [MIT License](LICENSE). Using it requires an Inlay account; see [pricing](https://inlay.cloud).
