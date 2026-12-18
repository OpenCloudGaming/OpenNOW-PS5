# SPDX-License-Identifier: GPL-3.0-or-later
FROM python:3.13-slim
RUN useradd --uid 10001 --no-create-home --shell /usr/sbin/nologin reports && mkdir /data && chown reports /data
COPY app.py /app/app.py
USER reports
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 REPORTS_BIND=0.0.0.0
EXPOSE 8710 8711
CMD ["python3", "-I", "/app/app.py"]
