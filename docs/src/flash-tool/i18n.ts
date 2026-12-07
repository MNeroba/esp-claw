import type { Lang } from "../site/locales";

export type { Lang };

export interface Strings {
  pageTitle: string;
  pageSubtitle: string;

  connectBtn: string;
  disconnectBtn: string;
  connectingMsg: string;
  notConnected: string;
  connectedTo: string;
  webSerialUnsupported: string;
  connectErrorPrefix: string;

  chooseChipLabel: string;
  chooseBrandLabel: string;
  chooseBoardLabel: string;
  chooseConsoleOutputLabel: string;
  chooseChipPlaceholder: string;
  chooseBrandPlaceholder: string;
  chooseConsoleOutputPlaceholder: string;
  boardAutoHint: string;
  selectedBoardLabel: string;
  noBrandSelected: string;
  noBoardSelected: string;
  boardFlashMeta: string;
  boardPsramMeta: string;
  psramUnknown: string;
  firmwareRequirementsLabel: string;
  firmwareDescriptionLabel: string;
  downloadFirmwareLocalLink: string;
  closeBtn: string;

  downloadBtn: string;
  flashBtn: string;
  flashBtnDisabledNoDevice: string;
  flashBtnDisabledNoFirmware: string;
  flashBtnDisabledNoConsoleOutput: string;
  flashBtnDisabledNoMatch: string;
  actionReadyHint: string;

  noFirmwareTitle: string;
  noFirmwareDesc: string;
  viewSupportedBoardsBtn: string;

  progressLabel: string;
  downloadingFirmware: string;
  writingFlash: string;
  waitingForDeviceInfo: string;
  flashSuccess: string;
  flashError: string;
  postFlashReconnectTitle: string;
  postFlashReconnectDesc: string;
  postFlashReconnectBtn: string;
  postFlashReconnectBusy: string;
  postFlashReconnectSuccess: string;
  postFlashReconnectError: string;

  wifiSectionTitle: string;
  wifiPrompt: string;
  wifiSameNetworkHint: string;
  wifiSsidLabel: string;
  wifiPasswordLabel: string;
  wifiPasswordLengthError: string;
  wifiSubmitBtn: string;
  wifiConnecting: string;
  wifiStatusProbeAttempt: string;
  wifiProbeError: string;
  wifiTimeoutError: string;
  wifiReadyTitle: string;
  wifiReadyDesc: string;
  openDeviceBtn: string;

  consoleToggleOpen: string;
  consoleToggleClose: string;
  consoleTitle: string;
  consoleClearBtn: string;
  consoleResetBtn: string;
  consoleResetUnsupported: string;
  consoleWaiting: string;
  consoleSendBtn: string;
  consoleSendPlaceholder: string;
  consoleCloseBtn: string;

  deviceChipLabel: string;
  deviceRevisionLabel: string;
  deviceFlashLabel: string;
  devicePsramLabel: string;

  quickLinkNoHardwareTitle: string;
  quickLinkNoHardwareDesc: string;
  quickLinkBoardsTitle: string;
  quickLinkBoardsDesc: string;

  tabFlash: string;
  tabConsole: string;
  consoleTabDisabledHint: string;

  modalStep1Title: string;
  modalStep2Title: string;
  modalStep3Title: string;
  terminalLabel: string;

  chooseApplicationLabel: string;
  chooseApplicationPlaceholder: string;
  chooseVersionLabel: string;
  chooseVersionPlaceholder: string;
  versionMaster: string;
  advancedSettingsLabel: string;
  eraseFlashBeforeFlash: string;
  partitionSelectionHint: string;
  erasingFlash: string;
  downloadingPartitions: string;
  mergingFirmware: string;
  downloadReady: string;
  downloadError: string;
  flashingPartition: string;
  loadingVersions: string;
  loadVersionsError: string;
}

const en: Strings = {
  pageTitle: "Flash Online",
  pageSubtitle:
    "Connect a supported ESP board, flash the merged firmware in your browser, then finish Wi-Fi setup.",

  connectBtn: "Connect",
  disconnectBtn: "Disconnect",
  connectingMsg: "Connecting…",
  notConnected: "No device connected",
  connectedTo: "Connected",
  webSerialUnsupported:
    "Web Serial API is not supported in this browser. Please use Chrome, Edge, or another Chromium-based browser.",
  connectErrorPrefix: "Connection failed: ",

  chooseChipLabel: "Choose Chip",
  chooseBrandLabel: "Choose Brand/Manufacturer/Series",
  chooseBoardLabel: "Choose Board",
  chooseConsoleOutputLabel: "Console Output",
  chooseChipPlaceholder: "Choose a chip",
  chooseBrandPlaceholder: "Choose a brand/manufacturer/series",
  chooseConsoleOutputPlaceholder: "Choose a console output",
  boardAutoHint: "Compatible boards are filtered automatically after device detection.",
  selectedBoardLabel: "Selected board",
  noBrandSelected: "No brand/manufacturer/series selected",
  noBoardSelected: "No board selected",
  boardFlashMeta: "Flash",
  boardPsramMeta: "PSRAM",
  psramUnknown: "unknown",
  firmwareRequirementsLabel: "Firmware requirements",
  firmwareDescriptionLabel: "Firmware description",
  downloadFirmwareLocalLink: "Download firmware locally",
  closeBtn: "Close",

  downloadBtn: "Download Firmware",
  flashBtn: "Flash Firmware",
  flashBtnDisabledNoDevice: "Connect a device first",
  flashBtnDisabledNoFirmware: "Select a board first",
  flashBtnDisabledNoConsoleOutput: "Select an available console output first",
  flashBtnDisabledNoMatch: "The selected board is not compatible with this device",
  actionReadyHint: "Select a compatible board, start flashing, and complete Wi-Fi setup.",

  noFirmwareTitle: "No compatible firmware found",
  noFirmwareDesc:
    "We couldn't find firmware matching your selected chip or the detected flash / PSRAM size.",
  viewSupportedBoardsBtn: "View supported chips & boards",

  progressLabel: "Progress",
  downloadingFirmware: "Downloading firmware…",
  writingFlash: "Writing firmware…",
  waitingForDeviceInfo: "Waiting for device info…",
  flashSuccess: "Flash complete. Waiting for the device to boot…",
  flashError: "Flash failed: ",
  postFlashReconnectTitle: "Reconnect serial after reset",
  postFlashReconnectDesc:
    "If you are flashing over ACM (Serial JTAG), the serial port may briefly disconnect after reset. Click below and select the device again to continue.",
  postFlashReconnectBtn: "Reconnect Serial",
  postFlashReconnectBusy: "Waiting for you to select the device in the browser…",
  postFlashReconnectSuccess: "Serial reconnected. Continuing device setup…",
  postFlashReconnectError: "Reconnection failed: ",

  wifiSectionTitle: "Wi-Fi Setup",
  wifiPrompt:
    "The device is not connected to Wi-Fi yet. Enter SSID and password to continue.",
  wifiSameNetworkHint:
    "Make sure ESP-Claw and your browser are on the same network.",
  wifiSsidLabel: "Wi-Fi SSID",
  wifiPasswordLabel: "Wi-Fi Password",
  wifiPasswordLengthError: "Wi-Fi password must be empty or at least 8 characters long.",
  wifiSubmitBtn: "Connect Wi-Fi",
  wifiConnecting: "Trying to connect to Wi-Fi…",
  wifiStatusProbeAttempt: "Querying Wi-Fi status ({current}/{total})…",
  wifiProbeError:
    "Unable to communicate with the device. Check whether Serial JTAG and UART are wired correctly. If the device is still in download mode, press RESET manually.",
  wifiTimeoutError: "Wi-Fi connection timed out. Please check the credentials and try again.",
  wifiReadyTitle: "Device is online",
  wifiReadyDesc: "Open the device web setup page to continue configuration.",
  openDeviceBtn: "Open http://{ip}/#start",

  consoleToggleOpen: "Console",
  consoleToggleClose: "Console",
  consoleTitle: "UART Console",
  consoleClearBtn: "Clear",
  consoleResetBtn: "RESET",
  consoleResetUnsupported: "RESET is not supported for the current serial mode.",
  consoleWaiting: "Console output will appear here after the device enters firmware mode.",
  consoleSendBtn: "Send",
  consoleSendPlaceholder: "Type a command…",
  consoleCloseBtn: "✕",

  deviceChipLabel: "Chip",
  deviceRevisionLabel: "Revision",
  deviceFlashLabel: "Flash",
  devicePsramLabel: "PSRAM",

  quickLinkNoHardwareTitle: "No hardware yet?",
  quickLinkNoHardwareDesc: "Assemble your ESP-Claw board",
  quickLinkBoardsTitle: "Have other ESP boards?",
  quickLinkBoardsDesc: "View supported board list",

  tabFlash: "Flash Online",
  tabConsole: "Console",
  consoleTabDisabledHint: "Connect a device and complete all setup first",

  modalStep1Title: "Download & Flash",
  modalStep2Title: "Wi-Fi Setup",
  modalStep3Title: "Wi-Fi Connected",
  terminalLabel: "Terminal",

  chooseApplicationLabel: "Application",
  chooseApplicationPlaceholder: "Choose an application",
  chooseVersionLabel: "Version",
  chooseVersionPlaceholder: "Choose a version",
  versionMaster: "Latest (master)",
  advancedSettingsLabel: "Advanced Settings",
  eraseFlashBeforeFlash: "Erase entire flash before flashing (may take a few minutes)",
  partitionSelectionHint: "Select partitions to flash.",
  erasingFlash: "Erasing flash (may take a few minutes)…",
  downloadingPartitions: "Downloading partition files…",
  mergingFirmware: "Merging partition files…",
  downloadReady: "Merged firmware is ready. Download started automatically.",
  downloadError: "Download failed: ",
  flashingPartition: "Flashing {name} at {offset}…",
  loadingVersions: "Loading versions…",
  loadVersionsError: "Failed to load version list",
};

const strings: Record<Lang, Strings> = {
  en,
};

export function getStrings(lang: Lang): Strings {
  return strings[lang] ?? strings.en;
}
