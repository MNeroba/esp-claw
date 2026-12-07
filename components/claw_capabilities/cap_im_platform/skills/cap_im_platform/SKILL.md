---
{
  "name": "cap_im_platform",
  "description": "How to send additional text, images, or local files back to IM chats.",
  "metadata": {
    "cap_groups": [
      "cap_im_tg"
    ]
  }
}
---

# IM Messaging

Use this skill only when the user asks to send an extra text message, image, or local file through an IM channel. Normal agent replies are sent automatically and do not need IM send tools.

## Channel Selection

Prefer the current request `source_cap`. Do not send through another IM channel unless the user explicitly asks. Do not invent a target chat when the current context or user request does not provide one.

| Channel | Text | Image | File | Chat target |
| --- | --- | --- | --- | --- |
| Telegram `cap_im_tg` | `tg_send_message` | `tg_send_image` | `tg_send_file` | May omit `chat_id` for current inbound replies when context has it. Explicit targets are numeric strings such as `123456789` or `-1001234567890`. |

## Chat Targets

For Telegram, pass explicit `chat_id` when starting a new outbound send or when the target would otherwise be ambiguous.

## Rules

- Call the direct channel capability: text tools for text, image tools for image files, and file tools for local non-image files.
- Use image tools for `.jpg`, `.jpeg`, `.png`, `.gif`, or `.webp`. Use file tools for non-image files such as `.txt`, `.json`, `.log`, `.csv`, `.pdf`, or archives.
- `path` must be a real local device path. If unknown, inspect storage first with file tools such as `list_dir`.
- Do not pass remote URLs directly to IM send tools. Download or locate the file on local storage first.
- In this demo app, inbound IM attachments are typically saved under `<storage_root>/inbox`.
- `caption` is optional for image and file sends.
- Telegram text is sent as a normal chat message; image and file sends use local paths on the device.
- If the send tool returns an error, report the error directly. Do not retry or switch channels unless the user asks.
- If a capability returns success text or JSON such as `{"ok":true}`, tell the user the message or file has already been sent; do not phrase it as pending.

## Workflow

1. Confirm the target channel from `source_cap` or the user's explicit request.
2. Determine whether the user wants text, an image, or a generic file.
3. Resolve the target chat according to the channel rules above.
4. Resolve the local file path when sending media.
5. Call the matching send capability directly.
6. After success, tell the user the message, image, or file has already been sent.

## Examples

Reply with text to the current Telegram chat:
```json
{
  "message": "The task has been completed."
}
```

Send an image to an explicit Telegram chat:
```json
{
  "chat_id": "-1001234567890",
  "path": "<storage_root>/inbox/capture.jpg",
  "caption": "Here is the image."
}
```
