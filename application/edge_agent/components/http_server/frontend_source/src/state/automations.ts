import { createSignal } from 'solid-js';

/**
 * Cross-page revision for the Automations list.
 *
 * Web Chat can confirm a draft while the Automations page is not mounted
 * (only one tab is rendered at a time). Bumping the revision keeps both pages
 * in sync if they are ever kept alive together, and is harmless otherwise:
 * the Automations page always loads fresh data when it mounts.
 */
const [automationsRevision, setAutomationsRevision] = createSignal(0);

export { automationsRevision };

export function requestAutomationsRefresh() {
  setAutomationsRevision((value) => value + 1);
}
