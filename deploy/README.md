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

## Email verification

New accounts get a 6-digit code by email and must enter it before using the
app (accounts created before this feature count as verified). Emails go out
over SMTP; set these in a `.env` file next to the compose file:

```bash
SMTP_URL=smtps://smtp.gmail.com:465        # or smtp://host:587 (STARTTLS is required)
SMTP_USER=you@gmail.com
SMTP_PASSWORD=your-app-password
MAIL_FROM=you@gmail.com                    # must be an address the SMTP account may send from
MAIL_FROM_NAME=Debill
```

and load it in the `split` service:

```yaml
    env_file:
      - .env
```

The repo's `.gitignore` already keeps `.env` out of git. Gmail needs an
[app password](https://myaccount.google.com/apppasswords) (2-step
verification on); Brevo, Mailgun, Resend and similar services give you SMTP
details too. Without `SMTP_URL` nothing is sent and the codes are printed to
`docker compose logs split` instead, which is fine for testing.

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
