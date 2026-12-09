FROM docker.io/confluentinc/cp-schema-registry:7.5.2@sha256:2f5bece1af61e2567dbb2721250291d30ee6517ce714c3a8f4e086c38df4f6fa

COPY --chmod=755 wait-for-kafka.sh /usr/local/bin/wait-for-kafka.sh

ENTRYPOINT ["/usr/local/bin/wait-for-kafka.sh"]
CMD ["/etc/confluent/docker/run"]
