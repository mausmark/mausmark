# Security

## Untrusted Markdown

Memory safety and excessive CPU or memory use while parsing untrusted
Markdown are in scope for 0.9.x. We do not guarantee a fixed time or
memory cost per byte. Limit input size and memory, and use a worker or
process with a deadline when parsing must not block other work.

The HTML renderer preserves raw HTML and does not filter URL schemes.
Applications that display untrusted output must sanitize HTML and
restrict URL schemes, including those on links and images.

## Reporting a vulnerability

Please keep suspected vulnerabilities, triggering inputs and crash
dumps out of public issues and pull requests.

On the [GitHub security page](https://github.com/mausmark/mausmark/security),
choose **Report a vulnerability** if available. If the option is
missing, open an issue titled **Private reporting unavailable** asking
for a private channel. Leave the issue body empty.

In the private report, include the affected version or Git revision,
platform, parser options, steps to reproduce and potential impact.
Use a minimal example with any personal data and credentials removed.
