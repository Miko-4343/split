# Deploying Split with Docker

The image builds the server and includes Tesseract (English + Slovenian) and
ImageMagick, so receipt scanning works out of the box. The SQLite database is
stored in the `split-data` volume, so it survives rebuilds.

## On the server

```bash
git clone https://github.com/Miko-4343/split.git
cd split
```

1. **Add the service** from `deploy/docker-compose.yml` to your compose setup,
   on the same network as nginx. Or run it on its own from `deploy/`:
   `docker compose up -d --build`
2. **Add the nginx server block** from `deploy/nginx-split.conf`. Replace
   `split.example.com` with your subdomain and point it at your certificate.
   Point the subdomain's DNS at the server first.
3. **Reload nginx**, e.g. `docker compose exec nginx nginx -s reload`.
4. Open `https://<your subdomain>`, register, create a group, and add your
   friend after they register.

## Updating

```bash
git pull
docker compose up -d --build split
```

## Quick test without nginx

```bash
docker build -t split .
docker run --rm -p 8080:8080 -v split-data:/data split
# then open http://<server-ip>:8080
```

## Notes

- Registration is open to anyone who has the URL.
- Back up the database with
  `docker compose cp split:/data/split.db ./split-backup.db`.
- To read other receipt languages, add `tesseract-ocr-<lang>` to the Dockerfile
  and pass it in `--ocr-lang`, e.g. `eng+slv+deu`.
