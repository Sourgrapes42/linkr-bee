# Static web terminal only. The browser connects to the Bee itself; this
# container never touches Bluetooth or the Bee's WebSocket.
FROM nginx:alpine
COPY web/ /usr/share/nginx/html/
# Optional: TLS + WebSocket proxy (see nginx-tls-ws.conf.example).
COPY deploy/web/nginx-default.conf /etc/nginx/conf.d/default.conf

