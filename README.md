# HamNoise

HamNoise is an entirely local neural-network noise reduction system for radio communications.

The project supports both CW and voice operation, including modes such as SSB, and runs as a web application in the browser.

Because the signal processing runs locally, HamNoise is suitable for offline environments and low-latency operation at the station.

## Web Demo

https://e04.github.io/HamNoise/

## Sample Audio

https://github.com/user-attachments/assets/69531c85-8816-4ccc-94bf-dc02f85d64b3

https://github.com/user-attachments/assets/e407554f-b80c-4428-b30c-ae4cf4efa6b9

## Comparison

- [RNNoise](https://github.com/xiph/rnnoise): Runs in real time, but it is a general-purpose voice denoiser and is not tuned for amateur radio audio.
- [RE-USE](https://huggingface.co/nvidia/RE-USE): High-quality results, but it processes whole files and cannot run in real time.
- [RM Noise](https://ournetplace.com/rm-noise/): Processing runs on a remote server, so it needs an internet connection and adds network latency.

## License

MIT. See [LICENSE](LICENSE).
