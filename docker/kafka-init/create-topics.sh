#!/bin/sh
set -eu

BOOTSTRAP=${KAFKA_BOOTSTRAP_SERVER:-kafka:9092}
PARTITIONS=${KAFKA_TOPIC_PARTITIONS:-3}

TOPICS="
vm.provision.requested
vm.provisioned
vm.provision.failed
vm.lifecycle.requested
vm.state.changed
vm.metrics.collected
vm.events.dlq
"

for topic in $TOPICS; do
    /opt/kafka/bin/kafka-topics.sh --bootstrap-server "$BOOTSTRAP" \
        --create --if-not-exists --topic "$topic" \
        --partitions "$PARTITIONS" --replication-factor 1
done

echo "kafka-init: topics ready"
