FROM public.ecr.aws/b0b8h2r4/test-ubuntu:latest
LABEL org.opencontainers.image.authors=hackers@arango.ai

ARG arch

RUN apt-get update --fix-missing && \
    apt-get install -y openjdk-21-jdk-headless git netcat-traditional && \
    apt-get upgrade -y && \
    rm -rf /var/cache/apt/archives /var/lib/apt/lists

ARG MVN_VER="3.9.16"
ARG MVN_SHA256="80ffca22aed9e8b9713a232f3394fd81d7f20322df75efdb2b047dbd3e3a23bb"
RUN cd /tmp/ && \
    wget https://repo.maven.apache.org/maven2/org/apache/maven/apache-maven/${MVN_VER}/apache-maven-${MVN_VER}-bin.tar.gz && \
    echo "${MVN_SHA256}  apache-maven-${MVN_VER}-bin.tar.gz" | sha256sum -c - && \
    tar xf apache-maven-${MVN_VER}-bin.tar.gz -C /opt && \
    echo 'export M3_HOME=/opt/apache-maven-${MVN_VER}\nexport MAVEN_HOME=/opt/apache-maven-${MVN_VER}\nexport PATH=${M3_HOME}/bin:${PATH}\n' > /etc/profile.d/maven.sh && \
    chmod +x /etc/profile.d/maven.sh && \
    ln -s /opt/apache-maven-${MVN_VER}/bin/mvn /usr/bin/ && \
    rm -f apache-maven-${MVN_VER}-bin.tar.gz

# The Maven cache is filled for the driver at this commit
ARG DRIVER_COMMIT="0b26267fad6aeec5c4a7b40104a3c669b9ff60f0"
RUN git clone -n --filter=tree:0 https://github.com/arangodb/arangodb-java-driver && \
  cd arangodb-java-driver && \
  git checkout -q ${DRIVER_COMMIT} && \
  find . -name 'pom.xml' | sort | xargs cat > /tmp/maven_cache_seed && \
  mvn test-compile -am -pl test-functional && \
  cd ..; rm -rf arangodb-java-driver
