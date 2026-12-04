# Deploying Split with Docker

The image builds the server and includes Tesseract (English + Slovenian) and
ImageMagick, so receipt scanning works out of the box. The SQLite database is
stored in the `split-data` volume, so it survives rebuilds.

## On the server

This assumes nginx already runs in its own container (here the
`new-portfolio` project) on the Docker network `new-portfolio_app-net`, with a
Cloudflare origin certificate. Check your network name with
`docker ps --format '{{.Names}}\t{{.Networks}}'` and change it in
`docker-compose.yml` if yours differs.

```bash
git clone https://github.com/Miko-4343/split.git
cd split/deploy
docker compose up -d --build
```

1. **Add a server block** to the nginx container's config:

   ```nginx
   server {
       listen 443 ssl;
       http2 on;
       server_name debill.example.com;           # your subdomain

       ssl_certificate     /etc/nginx/ssl/origin.pem;
       ssl_certificate_key /etc/nginx/ssl/private.key;

       client_max_body_size 12m;                 # receipt photos up to 10 MB

       # Resolve "split" per request, so nginx (and your other sites) still
       # start when this container is stopped.
       resolver 127.0.0.11 valid=30s;
       set $debill http://split:8080;

       location / {
           proxy_pass $debill;
           proxy_set_header Host $host;
           proxy_set_header X-Real-IP $remote_addr;
           proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
           proxy_set_header X-Forwarded-Proto https;
           proxy_read_timeout 90s;               # scanning can take a while
       }
   }
   ```

   and add the subdomain to your port-80 redirect block's `server_name`.
2. **Reload nginx** from its project folder:
   `docker compose exec nginx nginx -t && docker compose exec nginx nginx -s reload`
3. **DNS**: in Cloudflare, add a proxied `A` record for the subdomain pointing
   at the server, like your other subdomains.
4. Open `https://<your subdomain>`, register, create a group, and add your
   friend after they register.

## Updating

```bash
cd split
git pull
cd deploy && docker compose up -d --build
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
