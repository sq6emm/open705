# open705 tools/cwnn: training / export / benchmark container (CPU only)
#   docker build -t open705-cwnn-torch:1 --label owner=claude tools/cwnn
FROM python:3.12-slim
RUN pip install --no-cache-dir torch==2.8.0 --index-url https://download.pytorch.org/whl/cpu && \
    pip install --no-cache-dir numpy==2.1.3 scipy==1.14.1 onnxruntime==1.22.1
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 HOME=/tmp
